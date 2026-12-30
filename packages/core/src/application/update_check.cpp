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

bool ascii_ieq(char a, char b) {
    auto lower = [](char c) -> char { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
    return lower(a) == lower(b);
}

bool starts_with_url_scheme(std::string_view s, size_t pos) {
    auto match = [&](std::string_view prefix) {
        if (pos + prefix.size() > s.size()) return false;
        for (size_t i = 0; i < prefix.size(); i++) {
            if (!ascii_ieq(s[pos + i], prefix[i])) return false;
        }
        return true;
    };
    return match("http://") || match("https://");
}

bool is_ascii_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

}  // namespace

std::string compact_release_notes(std::string_view raw, size_t max_chars) {
    if (raw.empty() || max_chars == 0) return {};
    std::string out;
    out.reserve(std::min(raw.size(), max_chars * 2 + 8));

    bool in_tag = false;
    bool pending_space = false;
    bool pending_newline = false;
    for (size_t i = 0; i < raw.size();) {
        const unsigned char b = static_cast<unsigned char>(raw[i]);
        if (in_tag) {
            if (b == '>') in_tag = false;
            i++;
            continue;
        }
        if (b == '<') {
            in_tag = true;
            if (!out.empty()) pending_space = true;
            i++;
            continue;
        }
        if (starts_with_url_scheme(raw, i)) {
            while (i < raw.size() && !is_ascii_ws(raw[i]) && raw[i] != '<' && raw[i] != '>') i++;
            if (!out.empty()) pending_space = true;
            continue;
        }
        if (b == '\r' || b == '\n') {
            if (b == '\r' && i + 1 < raw.size() && raw[i + 1] == '\n') i++;
            if (!out.empty()) pending_newline = true;
            pending_space = false;
            i++;
            continue;
        }
        if (b == ' ' || b == '\t') {
            if (!out.empty() && !pending_newline) pending_space = true;
            i++;
            continue;
        }
        if (b < 0x20 || b == 0x7F) {
            i++;
            continue;
        }
        // UTF-8 C1 control characters U+0080..U+009F (0xC2 0x80..0x9F).
        if (b == 0xC2 && i + 1 < raw.size()) {
            const unsigned char b2 = static_cast<unsigned char>(raw[i + 1]);
            if (b2 >= 0x80 && b2 <= 0x9F) {
                i += 2;
                continue;
            }
        }
        // Replace U+2014 em dash (0xE2 0x80 0x94) with ASCII hyphen-minus.
        if (b == 0xE2 && i + 2 < raw.size() &&
            static_cast<unsigned char>(raw[i + 1]) == 0x80 &&
            static_cast<unsigned char>(raw[i + 2]) == 0x94) {
            if (pending_newline) out.push_back('\n');
            else if (pending_space) out.push_back(' ');
            pending_newline = false;
            pending_space = false;
            out.push_back('-');
            i += 3;
            continue;
        }
        if (pending_newline) out.push_back('\n');
        else if (pending_space) out.push_back(' ');
        pending_newline = false;
        pending_space = false;

        // Emit one full UTF-8 sequence safely.
        size_t len = 1;
        if ((b & 0xE0) == 0xC0 && i + 1 < raw.size()) len = 2;
        else if ((b & 0xF0) == 0xE0 && i + 2 < raw.size()) len = 3;
        else if ((b & 0xF8) == 0xF0 && i + 3 < raw.size()) len = 4;
        if (len > 1) {
            bool valid_cont = true;
            for (size_t k = 1; k < len; k++) {
                if ((static_cast<unsigned char>(raw[i + k]) & 0xC0) != 0x80) {
                    valid_cont = false;
                    break;
                }
            }
            if (!valid_cont) {
                i++;
                continue;
            }
        } else if ((b & 0xC0) == 0x80 || b >= 0xC0) {
            i++;
            continue;
        }
        out.append(raw.data() + i, len);
        i += len;
    }

    while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
    if (out.empty()) return {};

    size_t codepoints = 0;
    for (unsigned char c : out) {
        if ((c & 0xC0) != 0x80) codepoints++;
    }
    if (codepoints <= max_chars) return out;

    const size_t keep = max_chars > 3 ? max_chars - 3 : max_chars;
    size_t cut = 0;
    size_t seen = 0;
    while (cut < out.size()) {
        const unsigned char c = static_cast<unsigned char>(out[cut]);
        if ((c & 0xC0) != 0x80) {
            if (seen == keep) break;
            seen++;
        }
        cut++;
    }
    out.resize(cut);
    while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
    if (max_chars > 3) out += "...";
    return out;
}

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
                                  ports::UpdateChannel channel, std::string_view release_notes) {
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
        result.info.release_notes = compact_release_notes(release_notes);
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
    return evaluate_update(current_version, latest->version, channel, latest->release_notes);
}

bool should_start_auto_update_check(const UpdateAutoCheckGate &gate) {
    const bool home_ready = gate.home_screen && gate.home_idle;
    return !gate.already_attempted && !gate.check_in_flight &&
           (home_ready || gate.signin_screen) && !gate.modal_or_overlay && !gate.streaming_or_busy &&
           !gate.active_session;
}

}  // namespace xs::application
