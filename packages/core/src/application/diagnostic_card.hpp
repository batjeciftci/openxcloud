// Pure PII-free diagnostic summary formatter and redactor for shareable TV/mobile photos.
// Pure C++17: no SDL, OS, JSON, filesystem or network headers.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace xs::application {

struct DiagnosticCardInput {
    std::string app_version;
    std::string channel;
    std::string platform_label;
    std::string abi;
    std::string device_model;
    std::string renderer;
    std::string audio_info;
    std::string decoder;
    std::string region_bypass;
    std::string region;
    int audio_buffer_ms = 0;
    std::string stage;
    std::string error_summary;
};

namespace diag_card_detail {

inline bool is_alnum(unsigned char c) { return std::isalnum(c) != 0; }
inline bool is_hex(unsigned char c) { return std::isxdigit(c) != 0; }
inline bool is_base64url(unsigned char c) {
    return is_alnum(c) || c == '-' || c == '_' || c == '.' || c == '=';
}

inline std::string lower_copy(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

inline bool starts_with_ci(std::string_view s, size_t pos, std::string_view needle) {
    if (pos + needle.size() > s.size()) return false;
    for (size_t i = 0; i < needle.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(s[pos + i])) !=
            std::tolower(static_cast<unsigned char>(needle[i]))) {
            return false;
        }
    }
    return true;
}

inline bool is_multiword_sensitive_key(std::string_view raw) {
    std::string k = lower_copy(raw);
    if (k.empty()) return false;
    const size_t dot = k.rfind('.');
    if (dot != std::string::npos) k.erase(0, dot + 1);
    static constexpr const char *kNameKeys[] = {
        "gamertag", "console_name", "consolename", "real_name",
        "realname", "display_name", "displayname",
    };
    for (const char *candidate : kNameKeys) {
        if (k == candidate) return true;
    }
    return false;
}

inline bool is_sensitive_key(std::string_view raw) {
    if (is_multiword_sensitive_key(raw)) return true;
    std::string k = lower_copy(raw);
    if (k.empty()) return false;
    const size_t dot = k.rfind('.');
    if (dot != std::string::npos) k.erase(0, dot + 1);
    static constexpr const char *kKeys[] = {
        "token",        "access_token", "refresh_token", "id_token",      "user_token",
        "usertoken",    "xsts_token",   "xbl_token",     "authorization", "cookie",
        "secret",       "password",     "passwd",        "otc",           "code",
        "user_code",    "usercode",     "device_code",   "devicecode",    "auth_code",
        "email",        "xuid",         "account",       "account_id",    "accountid",
        "serial",       "serial_number","serialnumber",  "device_id",     "deviceid",
        "session_id",   "sessionid",    "duid",
    };
    for (const char *candidate : kKeys) {
        if (k == candidate) return true;
    }
    return false;
}

inline std::string strip_controls_and_collapse_ws(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool pending_space = false;
    for (unsigned char c : raw) {
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
            if (!out.empty()) pending_space = true;
            continue;
        }
        if (c < 0x20 || c == 0x7f) {
            if (!out.empty()) pending_space = true;
            continue;
        }
        if (pending_space) {
            out.push_back(' ');
            pending_space = false;
        }
        out.push_back(static_cast<char>(c));
    }
    return out;
}

inline bool is_token_boundary_end(unsigned char c) {
    return std::isspace(c) || c == '"' || c == '\'' || c == '<' || c == '>' || c == ')' ||
           c == ']' || c == '}';
}

inline std::string redact_urls_auth_and_keys(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        // Redact URL userinfo (scheme://user:pass@host) and query strings (?...).
        size_t scheme_len = 0;
        if (starts_with_ci(s, i, "https://")) scheme_len = 8;
        else if (starts_with_ci(s, i, "http://")) scheme_len = 7;
        else if (starts_with_ci(s, i, "wss://")) scheme_len = 6;
        else if (starts_with_ci(s, i, "ws://")) scheme_len = 5;
        if (scheme_len > 0 && (i == 0 || !is_alnum(static_cast<unsigned char>(s[i - 1])))) {
            size_t end = i + scheme_len;
            while (end < s.size() && !is_token_boundary_end(static_cast<unsigned char>(s[end]))) {
                ++end;
            }
            const size_t auth_start = i + scheme_len;
            size_t auth_end = auth_start;
            while (auth_end < end && s[auth_end] != '/' && s[auth_end] != '?' && s[auth_end] != '#') {
                ++auth_end;
            }
            size_t at_pos = std::string_view::npos;
            for (size_t a = auth_start; a < auth_end; ++a) {
                if (s[a] == '@') at_pos = a;
            }
            size_t rest_start = i;
            if (at_pos != std::string_view::npos) {
                out.append(s.data() + i, scheme_len);
                out += "[redacted]@";
                rest_start = at_pos + 1;
            }
            const size_t q = s.find('?', rest_start);
            if (q != std::string_view::npos && q < end) {
                out.append(s.data() + rest_start, q - rest_start);
                out += "?[redacted]";
            } else {
                out.append(s.data() + rest_start, end - rest_start);
            }
            i = end;
            continue;
        }
        if (s[i] == '?' && i + 1 < s.size() &&
            !std::isspace(static_cast<unsigned char>(s[i + 1]))) {
            size_t end = i + 1;
            bool has_query_char = false;
            while (end < s.size() && !is_token_boundary_end(static_cast<unsigned char>(s[end]))) {
                const char ch = s[end];
                if (ch == '=' || ch == '&') has_query_char = true;
                ++end;
            }
            if (has_query_char) {
                out += "?[redacted]";
                i = end;
                continue;
            }
        }
        // XBL3.0 x=<uhs>;<token> authorization value (must consume ';' inside token).
        if (starts_with_ci(s, i, "XBL3.0") &&
            (i == 0 || !is_alnum(static_cast<unsigned char>(s[i - 1])))) {
            size_t j = i + 6;
            while (j < s.size() && s[j] == ' ') ++j;
            if (j > i + 6 && starts_with_ci(s, j, "x=")) {
                size_t k = j + 2;
                while (k < s.size()) {
                    const unsigned char c = static_cast<unsigned char>(s[k]);
                    if (std::isspace(c) || c == '"' || c == '\'' || c == ',' || c == '&' ||
                        c == ')' || c == ']' || c == '}') {
                        break;
                    }
                    ++k;
                }
                out += "XBL3.0 [redacted]";
                i = k;
                continue;
            }
        }
        // Bearer / Basic authorization headers.
        if ((starts_with_ci(s, i, "Bearer") || starts_with_ci(s, i, "Basic")) &&
            (i == 0 || !is_alnum(static_cast<unsigned char>(s[i - 1])))) {
            const size_t word_len = starts_with_ci(s, i, "Bearer") ? 6 : 5;
            size_t j = i + word_len;
            while (j < s.size() && s[j] == ' ') ++j;
            if (j > i + word_len && j < s.size()) {
                out.append(s.data() + i, j - i);
                size_t k = j;
                while (k < s.size()) {
                    const unsigned char c = static_cast<unsigned char>(s[k]);
                    if (std::isspace(c) || c == '"' || c == '\'' || c == ',' || c == ';' ||
                        c == '&' || c == ')' || c == ']' || c == '}') {
                        break;
                    }
                    ++k;
                }
                out += "[redacted]";
                i = k;
                continue;
            }
        }
        // Sensitive key=value or key: value pairs.
        const bool key_start = std::isalpha(static_cast<unsigned char>(s[i])) || s[i] == '_' ||
                               s[i] == '"' || s[i] == '\'';
        if (key_start && (i == 0 || (!is_alnum(static_cast<unsigned char>(s[i - 1])) &&
                                     s[i - 1] != '_' && s[i - 1] != '.'))) {
            size_t k = i;
            char quote = 0;
            if (s[k] == '"' || s[k] == '\'') quote = s[k++];
            const size_t key_begin = k;
            while (k < s.size() && (is_alnum(static_cast<unsigned char>(s[k])) || s[k] == '_' ||
                                    s[k] == '-' || s[k] == '.')) {
                ++k;
            }
            std::string_view key = s.substr(key_begin, k - key_begin);
            if (quote) {
                if (k >= s.size() || s[k] != quote) key = {};
                else ++k;
            }
            size_t sep = k;
            while (sep < s.size() && s[sep] == ' ') ++sep;
            if (!key.empty() && sep < s.size() && (s[sep] == '=' || s[sep] == ':') &&
                is_sensitive_key(key)) {
                size_t val = sep + 1;
                while (val < s.size() && s[val] == ' ') ++val;
                out.append(s.data() + i, val - i);
                if (val < s.size() && (s[val] == '"' || s[val] == '\'')) {
                    const char vq = s[val];
                    out.push_back(vq);
                    size_t end = val + 1;
                    while (end < s.size() && s[end] != vq) {
                        if (s[end] == '\\' && end + 1 < s.size()) end += 2;
                        else ++end;
                    }
                    out += "[redacted]";
                    if (end < s.size()) {
                        out.push_back(vq);
                        ++end;
                    }
                    i = end;
                } else if (is_multiword_sensitive_key(key)) {
                    size_t end = val;
                    while (end < s.size()) {
                        const unsigned char c = static_cast<unsigned char>(s[end]);
                        if (c == ',' || c == ';' || c == '|' || c == '&' || c == ')' ||
                            c == ']' || c == '}' || c == '\r' || c == '\n') {
                            break;
                        }
                        ++end;
                    }
                    size_t trim = end;
                    while (trim > val && s[trim - 1] == ' ') --trim;
                    if (trim == val) {
                        i = val;
                        continue;
                    }
                    out += "[redacted]";
                    if (end > trim) out.append(s.data() + trim, end - trim);
                    i = end;
                } else {
                    size_t tok_start = val;
                    bool is_xbl = false;
                    if (starts_with_ci(s, val, "XBL3.0") &&
                        (val + 6 >= s.size() || !is_alnum(static_cast<unsigned char>(s[val + 6])))) {
                        size_t xj = val + 6;
                        while (xj < s.size() && s[xj] == ' ') ++xj;
                        if (xj > val + 6 && starts_with_ci(s, xj, "x=")) {
                            out += "XBL3.0 ";
                            tok_start = xj;
                            is_xbl = true;
                        }
                    } else if (starts_with_ci(s, val, "Bearer") &&
                               (val + 6 >= s.size() || !is_alnum(static_cast<unsigned char>(s[val + 6])))) {
                        tok_start = val + 6;
                    } else if (starts_with_ci(s, val, "Basic") &&
                               (val + 5 >= s.size() ||
                                !is_alnum(static_cast<unsigned char>(s[val + 5])))) {
                        tok_start = val + 5;
                    }
                    while (tok_start < s.size() && s[tok_start] == ' ') ++tok_start;
                    size_t end = tok_start;
                    while (end < s.size()) {
                        const unsigned char c = static_cast<unsigned char>(s[end]);
                        if (std::isspace(c) || c == ',' || (!is_xbl && c == ';') || c == '&' ||
                            c == '"' || c == '\'' || c == ')' || c == ']' || c == '}') {
                            break;
                        }
                        ++end;
                    }
                    if (end == tok_start) {
                        i = val;
                        continue;
                    }
                    out += "[redacted]";
                    i = end;
                }
                continue;
            }
        }
        out.push_back(s[i++]);
    }
    return out;
}

inline bool match_email(std::string_view s, size_t i, size_t &end) {
    auto local_char = [](unsigned char c) {
        return is_alnum(c) || c == '.' || c == '_' || c == '%' || c == '+' || c == '-';
    };
    if (!local_char(static_cast<unsigned char>(s[i]))) return false;
    if (i > 0 && local_char(static_cast<unsigned char>(s[i - 1]))) return false;
    size_t j = i;
    while (j < s.size() && local_char(static_cast<unsigned char>(s[j]))) ++j;
    if (j == i || j >= s.size() || s[j] != '@') return false;
    size_t k = j + 1;
    size_t dots = 0;
    size_t last_dot = std::string_view::npos;
    while (k < s.size()) {
        const unsigned char d = static_cast<unsigned char>(s[k]);
        if (is_alnum(d) || d == '-') {
            ++k;
        } else if (d == '.') {
            ++dots;
            last_dot = k;
            ++k;
        } else {
            break;
        }
    }
    // Preserve sentence-ending periods (e.g. "player.one@example.com.").
    while (k > j + 1 && s[k - 1] == '.') --k;
    dots = 0;
    last_dot = std::string_view::npos;
    for (size_t p = j + 1; p < k; ++p) {
        if (s[p] == '.') {
            ++dots;
            last_dot = p;
        }
    }
    if (dots == 0 || last_dot == std::string_view::npos || k - last_dot - 1 < 2) return false;
    if (k < s.size()) {
        const unsigned char next = static_cast<unsigned char>(s[k]);
        if (is_alnum(next) || next == '@') return false;
        if (next == '.' && k + 1 < s.size()) {
            const unsigned char after = static_cast<unsigned char>(s[k + 1]);
            if (is_alnum(after) || after == '.' || after == '@') return false;
        }
    }
    if (k - (j + 1) > 253) return false;
    end = k;
    return true;
}

inline bool match_ipv4(std::string_view s, size_t i, size_t &end) {
    if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    if (i > 0 && (std::isdigit(static_cast<unsigned char>(s[i - 1])) || s[i - 1] == '.' ||
                  std::isalpha(static_cast<unsigned char>(s[i - 1])))) {
        return false;
    }
    size_t k = i;
    for (int part = 0; part < 4; ++part) {
        const size_t start = k;
        int value = 0;
        while (k < s.size() && std::isdigit(static_cast<unsigned char>(s[k])) && k - start < 3) {
            value = value * 10 + (s[k] - '0');
            ++k;
        }
        if (k == start || value > 255) return false;
        if (part < 3) {
            if (k >= s.size() || s[k] != '.') return false;
            ++k;
        }
    }
    if (k < s.size()) {
        const unsigned char next = static_cast<unsigned char>(s[k]);
        if (std::isdigit(next) || std::isalpha(next)) return false;
        // Allow a sentence-ending '.' while rejecting 5-part dotted tokens (e.g. 1.2.3.4.5).
        if (next == '.' && k + 1 < s.size()) {
            const unsigned char after = static_cast<unsigned char>(s[k + 1]);
            if (std::isdigit(after) || std::isalpha(after) || after == '.') return false;
        }
    }
    end = k;
    return true;
}

inline bool match_mac(std::string_view s, size_t i, size_t &end) {
    if (!is_hex(static_cast<unsigned char>(s[i]))) return false;
    if (i > 0 && (is_hex(static_cast<unsigned char>(s[i - 1])) || s[i - 1] == ':' ||
                  s[i - 1] == '-')) {
        return false;
    }
    if (i + 2 >= s.size()) return false;
    const char sep = s[i + 2];
    if (sep != ':' && sep != '-') return false;
    size_t k = i;
    for (int pair = 0; pair < 6; ++pair) {
        if (k + 2 > s.size() || !is_hex(static_cast<unsigned char>(s[k])) ||
            !is_hex(static_cast<unsigned char>(s[k + 1]))) {
            return false;
        }
        k += 2;
        if (pair < 5) {
            if (k >= s.size() || s[k] != sep) return false;
            ++k;
        }
    }
    if (k < s.size() && (is_hex(static_cast<unsigned char>(s[k])) || s[k] == sep)) return false;
    end = k;
    return true;
}

inline bool valid_ipv6_token(std::string_view tok) {
    size_t colons = 0;
    for (char c : tok) {
        if (c == ':') ++colons;
    }
    if (colons < 2) return false;
    const size_t double_colon = tok.find("::");
    if (double_colon == std::string_view::npos && colons != 7) return false;
    if (tok.find(":::") != std::string_view::npos) return false;
    if (double_colon != std::string_view::npos &&
        tok.find("::", double_colon + 2) != std::string_view::npos) {
        return false;
    }
    size_t start = 0;
    int groups = 0;
    while (start <= tok.size()) {
        const size_t colon = tok.find(':', start);
        const std::string_view part =
            tok.substr(start, colon == std::string_view::npos ? std::string_view::npos : colon - start);
        if (!part.empty()) {
            if (part.find('.') != std::string_view::npos) {
                size_t ipv4_end = 0;
                if (!match_ipv4(part, 0, ipv4_end) || ipv4_end != part.size()) return false;
            } else {
                if (part.size() > 4) return false;
                for (char c : part) {
                    if (!is_hex(static_cast<unsigned char>(c))) return false;
                }
            }
            ++groups;
        } else if (double_colon == std::string_view::npos) {
            return false;
        }
        if (colon == std::string_view::npos) break;
        start = colon + 1;
    }
    return groups >= 1 && groups <= 8;
}

inline bool match_ipv6(std::string_view s, size_t i, size_t &end) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (!(is_hex(c) || c == ':')) return false;
    if (i > 0 && (is_alnum(static_cast<unsigned char>(s[i - 1])) || s[i - 1] == ':' ||
                  s[i - 1] == '.')) {
        return false;
    }
    size_t k = i;
    while (k < s.size()) {
        const unsigned char d = static_cast<unsigned char>(s[k]);
        if (is_hex(d) || d == ':' || d == '.') ++k;
        else break;
    }
    if (k == i) return false;
    if (k < s.size() && (is_alnum(static_cast<unsigned char>(s[k])) || s[k] == ':')) return false;
    std::string_view tok = s.substr(i, k - i);
    while (!tok.empty() && tok.back() == '.') tok.remove_suffix(1);
    if (tok.empty() || !valid_ipv6_token(tok)) return false;
    end = i + tok.size();
    // Consume optional IPv6 zone identifier (e.g. fe80::1%eth0).
    if (end < s.size() && s[end] == '%') {
        size_t z = end + 1;
        while (z < s.size() && (is_alnum(static_cast<unsigned char>(s[z])) || s[z] == '_' ||
                                s[z] == '-')) {
            ++z;
        }
        if (z > end + 1) end = z;
    }
    return true;
}

inline bool match_jwt(std::string_view s, size_t i, size_t &end) {
    if (i + 10 > s.size()) return false;
    if (s[i] != 'e' || s[i + 1] != 'y' || s[i + 2] != 'J') return false;
    if (i > 0 && s[i - 1] != '=' && is_base64url(static_cast<unsigned char>(s[i - 1]))) return false;
    size_t k = i;
    int dots = 0;
    while (k < s.size() && is_base64url(static_cast<unsigned char>(s[k]))) {
        if (s[k] == '.') ++dots;
        ++k;
    }
    if (dots >= 1 && k - i >= 12) {
        end = k;
        return true;
    }
    if (k - i >= 16) {
        end = k;
        return true;
    }
    return false;
}

inline std::string redact_patterns(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        size_t end = 0;
        if (match_email(s, i, end)) {
            out += "[redacted-email]";
            i = end;
            continue;
        }
        if (match_mac(s, i, end)) {
            out += "[redacted-mac]";
            i = end;
            continue;
        }
        if (match_ipv4(s, i, end)) {
            out += "[redacted-ip]";
            i = end;
            continue;
        }
        if (match_ipv6(s, i, end)) {
            out += "[redacted-ip]";
            i = end;
            continue;
        }
        if (match_jwt(s, i, end)) {
            out += "[redacted-jwt]";
            i = end;
            continue;
        }
        auto token_char = [](unsigned char x) {
            return is_alnum(x) || x == '.' || x == '_' || x == '~' || x == '+' || x == '/' ||
                   x == '=' || x == '-';
        };
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '=') {
            out.push_back('=');
            ++i;
            continue;
        }
        if (token_char(c) &&
            (i == 0 || s[i - 1] == '=' || !token_char(static_cast<unsigned char>(s[i - 1])))) {
            size_t k = i;
            size_t first_eq = std::string_view::npos;
            while (k < s.size() && token_char(static_cast<unsigned char>(s[k]))) {
                if (s[k] == '=' && first_eq == std::string_view::npos) first_eq = k;
                ++k;
            }
            // Keep trailing base64 '=' padding attached; stop before an interior '=' so key=value
            // values (e.g. ipv4=192.168.1.42, mac=aa-bb-cc-dd-ee-ff) are matched on the next iteration.
            bool internal_eq = false;
            if (first_eq != std::string_view::npos) {
                for (size_t e = first_eq; e < k; ++e) {
                    if (s[e] != '=') {
                        internal_eq = true;
                        break;
                    }
                }
            }
            if (internal_eq) {
                out.append(s.data() + i, first_eq - i + 1);
                i = first_eq + 1;
                continue;
            }
            if (k - i >= 32) {
                out += "[redacted-token]";
            } else {
                out.append(s.data() + i, k - i);
            }
            i = k;
            continue;
        }
        out.push_back(s[i++]);
    }
    return out;
}

inline std::string truncate_utf8_bytes(std::string s, size_t max_bytes) {
    if (max_bytes == 0) return {};
    if (s.size() <= max_bytes) return s;
    const bool ellipsis = max_bytes >= 3;
    size_t cut = ellipsis ? max_bytes - 3 : max_bytes;
    // Step back from any UTF-8 continuation bytes so we never split a codepoint.
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    s.resize(cut);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (ellipsis) s += "...";
    return s;
}

inline std::string clean_field(std::string_view raw, size_t max_bytes, std::string_view fallback) {
    std::string clean = redact_patterns(redact_urls_auth_and_keys(strip_controls_and_collapse_ws(raw)));
    clean = truncate_utf8_bytes(std::move(clean), max_bytes);
    if (clean.empty()) return std::string(fallback);
    return clean;
}

}  // namespace diag_card_detail

inline std::string sanitize_diagnostic_text(std::string_view raw, size_t max_bytes = 240) {
    const std::string normalized = diag_card_detail::strip_controls_and_collapse_ws(raw);
    const std::string redacted =
        diag_card_detail::redact_patterns(diag_card_detail::redact_urls_auth_and_keys(normalized));
    return diag_card_detail::truncate_utf8_bytes(redacted, max_bytes);
}

// Formats a compact <= 12-line photo-readable diagnostic card with zero PII.
inline std::string format_diagnostic_card(const DiagnosticCardInput &in) {
    std::vector<std::string> lines;
    lines.reserve(9);

    const std::string version = diag_card_detail::clean_field(in.app_version, 32, "unknown");
    const std::string channel = diag_card_detail::clean_field(in.channel, 24, "");
    lines.push_back(channel.empty() ? ("App: " + version) : ("App: " + version + " (" + channel + ")"));

    const std::string platform = diag_card_detail::clean_field(in.platform_label, 48, "unknown");
    const std::string abi = diag_card_detail::clean_field(in.abi, 24, "");
    lines.push_back(abi.empty() ? ("Platform: " + platform) : ("Platform: " + platform + " | " + abi));

    const std::string model = diag_card_detail::clean_field(in.device_model, 48, "");
    if (!model.empty()) lines.push_back("Device: " + model);

    const std::string renderer = diag_card_detail::clean_field(in.renderer, 40, "");
    if (!renderer.empty()) lines.push_back("Renderer: " + renderer);

    const std::string audio = diag_card_detail::clean_field(in.audio_info, 32, "n/a");
    if (in.audio_buffer_ms > 0) {
        lines.push_back("Audio: " + audio + " (" + std::to_string(in.audio_buffer_ms) + " ms)");
    } else {
        lines.push_back("Audio: " + audio);
    }

    const std::string decoder = diag_card_detail::clean_field(in.decoder, 32, "");
    if (!decoder.empty()) lines.push_back("Decoder: " + decoder);

    const std::string region = diag_card_detail::clean_field(in.region, 24, "auto");
    const std::string bypass = diag_card_detail::clean_field(in.region_bypass, 16, "off");
    lines.push_back("Region: " + region + " | Bypass: " + bypass);

    const std::string stage = diag_card_detail::clean_field(in.stage, 24, "idle");
    lines.push_back("Stage: " + stage);

    const std::string err = sanitize_diagnostic_text(in.error_summary, 180);
    lines.push_back("Error: " + (err.empty() ? std::string("none") : err));

    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) out.push_back('\n');
        out += lines[i];
    }
    return out;
}

}  // namespace xs::application
