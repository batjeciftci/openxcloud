#include "application/diagnostics_redaction.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace xs::application {
namespace {

bool is_alnum(unsigned char c) { return std::isalnum(c) != 0; }
bool is_hex(unsigned char c) { return std::isxdigit(c) != 0; }

std::string lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool starts_with_ci(const std::string &s, size_t pos, const char *needle) {
    size_t n = 0;
    while (needle[n]) {
        if (pos + n >= s.size()) return false;
        if (std::tolower(static_cast<unsigned char>(s[pos + n])) !=
            std::tolower(static_cast<unsigned char>(needle[n])))
            return false;
        ++n;
    }
    return true;
}

bool sensitive_key(const std::string &raw) {
    std::string k = lower_copy(raw);
    if (k.empty()) return false;
    // Strip a dotted prefix ("response.access_token" -> "access_token").
    size_t dot = k.rfind('.');
    if (dot != std::string::npos) k = k.substr(dot + 1);
    static const char *const keys[] = {
        "token",         "access_token", "refresh_token", "id_token",      "user_token",
        "usertoken",     "xsts_token",   "xbl_token",    "authorization", "cookie",
        "secret",        "password",     "passwd",       "otc",           "code",
        "user_code",     "usercode",     "device_code",  "devicecode",    "auth_code",
        "email",         "gamertag",     "display_name", "displayname",   "real_name",
        "realname",      "xuid",         "account",      "account_id",    "accountid",
        "serial",        "serial_number", "serialnumber", "device_id",     "deviceid",
        "server_id",     "serverid",     "session_id",   "sessionid",     "session_path",
        "sessionpath",   "transfer_uri", "transferuri",  "tokens",
        "pin",           "pairing_pin",  "pairingpin",   "hmac",          "signature",
        "nonce",         "nonce_p",      "nonce_t",      "shared_secret", "sharedsecret",
        "shared_secret_hex", "companion_key", "companionkey",
        "pk_p",          "pk_t",         "phone_proof",  "tv_proof",      "pair_key",
    };
    for (const char *candidate : keys)
        if (k == candidate) return true;
    return false;
}

// Redacts URL query strings, sensitive key=value pairs and Bearer/Basic credentials.
std::string redact_assignments(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        // URL query string: keep scheme/host/path, replace ?query with ?[redacted].
        if ((starts_with_ci(s, i, "http://") || starts_with_ci(s, i, "https://") ||
             starts_with_ci(s, i, "openxcloud-cast://")) &&
            (i == 0 || !is_alnum(static_cast<unsigned char>(s[i - 1])))) {
            size_t end = i;
            while (end < s.size()) {
                unsigned char c = static_cast<unsigned char>(s[end]);
                if (std::isspace(c) || c == '"' || c == '\'' || c == '<' || c == '>' || c == ')' ||
                    c == ']' || c == '}')
                    break;
                ++end;
            }
            size_t q = s.find('?', i);
            if (q != std::string::npos && q < end) {
                out.append(s, i, q - i);
                out += "?[redacted]";
                i = end;
            } else {
                out.append(s, i, end - i);
                i = end;
            }
            continue;
        }
        // Authorization schemes with a following opaque token.
        if ((starts_with_ci(s, i, "Bearer") || starts_with_ci(s, i, "Basic")) &&
            (i == 0 || !is_alnum(static_cast<unsigned char>(s[i - 1])))) {
            size_t word_end = i + (starts_with_ci(s, i, "Bearer") ? 6 : 5);
            size_t j = word_end;
            while (j < s.size() && (s[j] == ' ' || s[j] == '\t')) ++j;
            if (j > word_end && j < s.size()) {
                out.append(s, i, word_end - i);
                out.append(s, word_end, j - word_end);
                size_t k = j;
                while (k < s.size()) {
                    unsigned char c = static_cast<unsigned char>(s[k]);
                    if (std::isspace(c) || c == '"' || c == '\'' || c == ',' || c == ';' || c == '&') break;
                    ++k;
                }
                out += "[redacted]";
                i = k;
                continue;
            }
        }
        // key=value or key: value for sensitive keys (quoted or bare).
        bool key_start = std::isalpha(static_cast<unsigned char>(s[i])) || s[i] == '_' || s[i] == '"' ||
                         s[i] == '\'';
        if (key_start && (i == 0 || (!is_alnum(static_cast<unsigned char>(s[i - 1])) &&
                                    s[i - 1] != '_' && s[i - 1] != '.'))) {
            size_t k = i;
            char quote = 0;
            if (s[k] == '"' || s[k] == '\'') quote = s[k++];
            size_t key_begin = k;
            while (k < s.size() &&
                   (is_alnum(static_cast<unsigned char>(s[k])) || s[k] == '_' || s[k] == '-' || s[k] == '.'))
                ++k;
            std::string key = s.substr(key_begin, k - key_begin);
            if (quote) {
                if (k >= s.size() || s[k] != quote) key.clear();
                else ++k;
            }
            size_t sep = k;
            while (sep < s.size() && (s[sep] == ' ' || s[sep] == '\t')) ++sep;
            if (!key.empty() && sep < s.size() && (s[sep] == '=' || s[sep] == ':') && sensitive_key(key)) {
                size_t value = sep + 1;
                while (value < s.size() && (s[value] == ' ' || s[value] == '\t')) ++value;
                out.append(s, i, value - i);
                if (value < s.size() && (s[value] == '"' || s[value] == '\'')) {
                    char vq = s[value];
                    out.push_back(vq);
                    size_t end = value + 1;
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
                } else {
                    size_t end = value;
                    size_t token_start = value;
                    if (starts_with_ci(s, value, "Bearer") &&
                        (value + 6 >= s.size() || !is_alnum(static_cast<unsigned char>(s[value + 6])))) {
                        token_start = value + 6;
                    } else if (starts_with_ci(s, value, "Basic") &&
                               (value + 5 >= s.size() ||
                                !is_alnum(static_cast<unsigned char>(s[value + 5])))) {
                        token_start = value + 5;
                    }
                    while (token_start < s.size() && (s[token_start] == ' ' || s[token_start] == '\t'))
                        ++token_start;
                    end = token_start;
                    while (end < s.size()) {
                        unsigned char c = static_cast<unsigned char>(s[end]);
                        if (std::isspace(c) || c == ',' || c == ';' || c == '&') break;
                        if (c == '"' || c == '\'' || c == ')' || c == ']' || c == '}') break;
                        ++end;
                    }
                    if (end == token_start) {
                        // Nothing after the separator (for example "token: ..." prose); keep as-is.
                        i = value;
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

bool match_email(const std::string &s, size_t i, size_t &end) {
    auto local_char = [](unsigned char c) {
        return std::isalnum(c) || c == '.' || c == '_' || c == '%' || c == '+' || c == '-';
    };
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (!local_char(c)) return false;
    if (i > 0 && local_char(static_cast<unsigned char>(s[i - 1]))) return false;
    size_t j = i;
    while (j < s.size() && local_char(static_cast<unsigned char>(s[j]))) ++j;
    if (j == i || j >= s.size() || s[j] != '@') return false;
    size_t k = j + 1;
    size_t domain_dots = 0;
    size_t last_dot = std::string::npos;
    while (k < s.size()) {
        unsigned char d = static_cast<unsigned char>(s[k]);
        if (std::isalnum(d) || d == '-') {
            ++k;
        } else if (d == '.') {
            ++domain_dots;
            last_dot = k;
            ++k;
        } else {
            break;
        }
    }
    if (domain_dots == 0 || last_dot == std::string::npos || k - last_dot - 1 < 2) return false;
    if (k < s.size() && (std::isalnum(static_cast<unsigned char>(s[k])) || s[k] == '.' || s[k] == '@'))
        return false;
    if (k - (j + 1) > 253) return false;
    end = k;
    return true;
}

bool match_ipv4(const std::string &s, size_t i, size_t &end) {
    if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    if (i > 0 && (std::isdigit(static_cast<unsigned char>(s[i - 1])) || s[i - 1] == '.' ||
                  std::isalpha(static_cast<unsigned char>(s[i - 1]))))
        return false;
    size_t k = i;
    for (int part = 0; part < 4; part++) {
        size_t start = k;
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
    if (k < s.size() && (std::isdigit(static_cast<unsigned char>(s[k])) || s[k] == '.' ||
                         std::isalpha(static_cast<unsigned char>(s[k]))))
        return false;
    end = k;
    return true;
}

bool match_mac(const std::string &s, size_t i, size_t &end) {
    if (!is_hex(static_cast<unsigned char>(s[i]))) return false;
    if (i > 0 && (is_hex(static_cast<unsigned char>(s[i - 1])) || s[i - 1] == ':')) return false;
    size_t k = i;
    for (int pair = 0; pair < 6; pair++) {
        if (k + 2 > s.size() || !is_hex(static_cast<unsigned char>(s[k])) ||
            !is_hex(static_cast<unsigned char>(s[k + 1])))
            return false;
        k += 2;
        if (pair < 5) {
            if (k >= s.size() || s[k] != ':') return false;
            ++k;
        }
    }
    if (k < s.size() && (is_hex(static_cast<unsigned char>(s[k])) || s[k] == ':')) return false;
    end = k;
    return true;
}

bool valid_ipv6_token(const std::string &tok) {
    size_t colons = static_cast<size_t>(std::count(tok.begin(), tok.end(), ':'));
    if (colons < 2) return false;
    if (tok.find("::") == std::string::npos && colons != 7) return false;
    if (tok.find(":::") != std::string::npos) return false;
    size_t double_colon = tok.find("::");
    if (double_colon != std::string::npos &&
        tok.find("::", double_colon + 2) != std::string::npos)
        return false;
    size_t start = 0;
    int groups = 0;
    while (start <= tok.size()) {
        size_t colon = tok.find(':', start);
        std::string part = tok.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
        if (!part.empty()) {
            // Embedded IPv4 tail (e.g. ::ffff:192.0.2.1).
            if (part.find('.') != std::string::npos) {
                size_t end = 0;
                if (!match_ipv4(part, 0, end) || end != part.size()) return false;
            } else {
                if (part.size() > 4) return false;
                for (char c : part)
                    if (!is_hex(static_cast<unsigned char>(c))) return false;
            }
            groups++;
        } else if (double_colon == std::string::npos) {
            return false;
        }
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    return groups >= 1 && groups <= 8;
}

bool match_ipv6(const std::string &s, size_t i, size_t &end) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (!(is_hex(c) || c == ':')) return false;
    if (i > 0 && (is_alnum(static_cast<unsigned char>(s[i - 1])) || s[i - 1] == ':' || s[i - 1] == '.'))
        return false;
    size_t k = i;
    while (k < s.size()) {
        unsigned char d = static_cast<unsigned char>(s[k]);
        if (is_hex(d) || d == ':' || d == '.') ++k;
        else break;
    }
    if (k == i) return false;
    if (k < s.size() && (is_alnum(static_cast<unsigned char>(s[k])) || s[k] == ':')) return false;
    std::string tok = s.substr(i, k - i);
    while (!tok.empty() && tok.back() == '.') tok.pop_back();
    if (tok.empty()) return false;
    if (!valid_ipv6_token(tok)) return false;
    end = i + tok.size();
    return true;
}

bool match_device_code(const std::string &s, size_t i, size_t &end) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (!(std::isupper(c) || std::isdigit(c))) return false;
    if (i > 0 && (is_alnum(static_cast<unsigned char>(s[i - 1])) || s[i - 1] == '-')) return false;
    size_t k = i;
    size_t first = 0;
    while (k < s.size() && (std::isupper(static_cast<unsigned char>(s[k])) ||
                            std::isdigit(static_cast<unsigned char>(s[k])))) {
        ++k;
        ++first;
    }
    if (first < 4 || first > 6 || k >= s.size() || s[k] != '-') return false;
    size_t dash = k++;
    size_t second = 0;
    while (k < s.size() && (std::isupper(static_cast<unsigned char>(s[k])) ||
                            std::isdigit(static_cast<unsigned char>(s[k])))) {
        ++k;
        ++second;
    }
    if (second < 4 || second > 6) return false;
    if (k < s.size() && (is_alnum(static_cast<unsigned char>(s[k])) || s[k] == '-')) return false;
    (void) dash;
    end = k;
    return true;
}

std::string redact_patterns(const std::string &s) {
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
        if (match_device_code(s, i, end)) {
            out += "[redacted-code]";
            i = end;
            continue;
        }
        unsigned char c = static_cast<unsigned char>(s[i]);
        auto token_char = [](unsigned char x) {
            return std::isalnum(x) || x == '.' || x == '_' || x == '~' || x == '+' || x == '/' ||
                   x == '=' || x == '-';
        };
        if (token_char(c) && (i == 0 || !token_char(static_cast<unsigned char>(s[i - 1])))) {
            size_t k = i;
            while (k < s.size() && token_char(static_cast<unsigned char>(s[k]))) ++k;
            if (k - i >= 32) {
                out += "[redacted-token]";
            } else {
                out.append(s, i, k - i);
            }
            i = k;
            continue;
        }
        out.push_back(s[i++]);
    }
    return out;
}

}  // namespace

namespace {

std::string redact_terms(const std::string &text, const std::vector<std::string> &terms) {
    if (text.empty() || terms.empty()) return text;
    std::vector<std::string> filtered;
    for (const auto &term : terms) {
        if (term.size() >= 3 && term.size() <= 256) filtered.push_back(lower_copy(term));
    }
    if (filtered.empty()) return text;
    std::sort(filtered.begin(), filtered.end(), [](const std::string &a, const std::string &b) {
        return a.size() > b.size();
    });
    std::string lower = lower_copy(text);
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        bool matched = false;
        for (const auto &term : filtered) {
            if (i + term.size() <= lower.size() && lower.compare(i, term.size(), term) == 0) {
                out += "[redacted]";
                i += term.size();
                matched = true;
                break;
            }
        }
        if (!matched) out.push_back(text[i++]);
    }
    return out;
}

}  // namespace

std::string redact_secrets(const std::string &text) {
    return redact_patterns(redact_assignments(text));
}

std::string redact_secrets(const std::string &text, const std::vector<std::string> &private_terms) {
    return redact_patterns(redact_assignments(redact_terms(text, private_terms)));
}

ports::DiagnosticState sanitize_diagnostic_state(ports::DiagnosticState state,
                                                 const std::vector<std::string> &private_terms) {
    auto r = [&](std::string &s) { s = redact_secrets(s, private_terms); };
    r(state.screen);
    r(state.modal);
    r(state.busy_title);
    r(state.busy_detail);
    r(state.error_title);
    r(state.error_message);
    r(state.error_ok_label);
    r(state.focus.path);
    r(state.focus.kind);
    r(state.focus.id);
    r(state.focus.label);
    for (auto &a : state.actions) {
        r(a.id);
        r(a.label);
        r(a.kind);
    }
    r(state.settings.resolution_label);
    r(state.settings.fps_label);
    r(state.settings.bitrate_label);
    r(state.settings.audio_label);
    r(state.settings.locale_label);
    r(state.settings.codec_label);
    r(state.settings.layout_label);
    r(state.settings.deadzone_label);
    r(state.settings.region);
    r(state.stream.item);
    r(state.stream.region);
    r(state.stream.codec);
    r(state.input.pad_name);
    for (auto &c : state.input.capabilities) r(c);
    r(state.signin_error);
    r(state.search_query);
    r(state.update.current_version);
    r(state.update.dialog);
    r(state.update.latest_version);
    r(state.update.release_url);
    r(state.update.toast_text);
    r(state.pair_status);
    r(state.webos_release);
    return state;
}

}  // namespace xs::application
