// Pure update version parsing, comparison and channel page URL policy.
#include "application/update_check.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

namespace xs::application {
namespace {

constexpr const char *kReleasePagePrefix =
    "https://github.com/batjeciftci/openxcloud/releases/tag/v";
constexpr const char *kPreviewPageUrl =
    "https://github.com/batjeciftci/openxcloud/releases/tag/preview";

std::string_view trim_ascii(std::string_view s) {
    auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
    while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
    return s;
}

}  // namespace

std::optional<ParsedVersion> parse_version(std::string_view text) {
    std::string_view s = trim_ascii(text);
    if (s.empty()) return std::nullopt;
    if (s.front() == 'v' || s.front() == 'V') s.remove_prefix(1);
    if (s.empty() || s.size() > 64) return std::nullopt;

    ParsedVersion out;
    size_t start = 0;
    for (;;) {
        const size_t dot = s.find('.', start);
        const std::string_view part = s.substr(start, dot == std::string_view::npos ? s.size() - start : dot - start);
        if (part.empty() || part.size() > 9) return std::nullopt;
        if (part.size() > 1 && part.front() == '0') return std::nullopt;
        unsigned int value = 0;
        for (char c : part) {
            if (c < '0' || c > '9') return std::nullopt;
            value = value * 10u + static_cast<unsigned int>(c - '0');
        }
        out.parts.push_back(value);
        if (out.parts.size() > 8) return std::nullopt;
        if (dot == std::string_view::npos) break;
        start = dot + 1;
        if (start == s.size()) return std::nullopt;  // trailing dot
    }
    if (out.parts.empty()) return std::nullopt;
    return out;
}

int compare_versions(const ParsedVersion &a, const ParsedVersion &b) {
    const size_t n = std::max(a.parts.size(), b.parts.size());
    for (size_t i = 0; i < n; i++) {
        const unsigned int av = i < a.parts.size() ? a.parts[i] : 0u;
        const unsigned int bv = i < b.parts.size() ? b.parts[i] : 0u;
        if (av < bv) return -1;
        if (av > bv) return 1;
    }
    return 0;
}

std::string canonical_version(const ParsedVersion &version) {
    std::string out;
    for (size_t i = 0; i < version.parts.size(); i++) {
        if (i) out.push_back('.');
        out += std::to_string(version.parts[i]);
    }
    return out;
}

bool is_valid_version(std::string_view text) { return parse_version(text).has_value(); }

bool is_newer_version(std::string_view current_version, std::string_view candidate_version) {
    const auto current = parse_version(current_version);
    const auto candidate = parse_version(candidate_version);
    if (!current || !candidate) return false;
    return compare_versions(*candidate, *current) > 0;
}

std::string release_page_url(std::string_view version, ports::UpdateChannel channel) {
    const auto parsed = parse_version(version);
    if (!parsed) return {};
    if (channel == ports::UpdateChannel::Preview) return kPreviewPageUrl;
    return std::string(kReleasePagePrefix) + canonical_version(*parsed);
}

bool is_release_page_url(std::string_view url) {
    if (url == kPreviewPageUrl) return true;
    const std::string_view prefix(kReleasePagePrefix);
    if (url.size() <= prefix.size() || url.substr(0, prefix.size()) != prefix) return false;
    const std::string_view version = url.substr(prefix.size());
    if (version.empty()) return false;
    const auto parsed = parse_version(version);
    if (!parsed) return false;
    return canonical_version(*parsed) == version;
}

UpdateCheckResult evaluate_update(const std::string &current_version, const std::string &latest_version,
                                  ports::UpdateChannel channel) {
    UpdateCheckResult result;
    result.info.current_version = current_version;
    const auto current = parse_version(current_version);
    if (!current) {
        result.status = UpdateCheckStatus::Invalid;
        result.error_code = "update.invalid_current";
        return result;
    }
    result.info.current_version = canonical_version(*current);
    const auto latest = parse_version(latest_version);
    if (!latest) {
        result.status = UpdateCheckStatus::Invalid;
        result.error_code = "update.invalid_version";
        return result;
    }
    result.info.latest_version = canonical_version(*latest);
    if (compare_versions(*latest, *current) > 0) {
        result.status = UpdateCheckStatus::Available;
        result.info.release_url = release_page_url(result.info.latest_version, channel);
    } else {
        result.status = UpdateCheckStatus::UpToDate;
    }
    return result;
}

UpdateCheckResult check_for_update(ports::UpdatePort &port, const std::string &current_version,
                                   ports::UpdateChannel channel) {
    if (!parse_version(current_version)) {
        UpdateCheckResult result;
        result.status = UpdateCheckStatus::Invalid;
        result.info.current_version = current_version;
        result.error_code = "update.invalid_current";
        return result;
    }
    const auto latest = port.fetch_latest_release();
    if (!latest) {
        UpdateCheckResult result;
        result.status = UpdateCheckStatus::Error;
        result.info.current_version = current_version;
        result.error_code = latest.error().code.empty() ? "update.network" : latest.error().code;
        return result;
    }
    return evaluate_update(current_version, latest->version, channel);
}

bool should_start_auto_update_check(const UpdateAutoCheckGate &gate) {
    return !gate.already_attempted && !gate.check_in_flight &&
           gate.home_screen && gate.home_idle && !gate.modal_or_overlay && !gate.streaming_or_busy &&
           !gate.active_session;
}

}  // namespace xs::application
