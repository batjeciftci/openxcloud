#include "diagnostics_protocol.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <limits>

namespace xs::diagnostics {
namespace {

bool hex_digit(char c, unsigned &value) {
    if (c >= '0' && c <= '9') {
        value = static_cast<unsigned>(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        value = static_cast<unsigned>(c - 'a' + 10);
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        value = static_cast<unsigned>(c - 'A' + 10);
        return true;
    }
    return false;
}

void append_utf8(std::string &out, unsigned cp) {
    if (cp <= 0x7f) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7ff) {
        out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else if (cp <= 0xffff) {
        out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else {
        out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    }
}

void skip_ws(const std::string &s, size_t &i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
}

bool parse_hex4(const std::string &s, size_t &i, unsigned &out) {
    if (i + 4 > s.size()) return false;
    unsigned value = 0;
    for (int n = 0; n < 4; n++) {
        unsigned nibble = 0;
        if (!hex_digit(s[i + static_cast<size_t>(n)], nibble)) return false;
        value = (value << 4) | nibble;
    }
    i += 4;
    out = value;
    return true;
}

bool parse_string(const std::string &s, size_t &i, std::string &out, std::string &error) {
    if (i >= s.size() || s[i] != '"') {
        error = "expected_string";
        return false;
    }
    ++i;
    out.clear();
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i++]);
        if (c == '"') return true;
        if (c < 0x20) {
            error = "invalid_string_control";
            return false;
        }
        if (c != '\\') {
            out.push_back(static_cast<char>(c));
            continue;
        }
        if (i >= s.size()) {
            error = "truncated_escape";
            return false;
        }
        char esc = s[i++];
        switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                unsigned cp = 0;
                if (!parse_hex4(s, i, cp)) {
                    error = "invalid_unicode_escape";
                    return false;
                }
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    if (i + 2 > s.size() || s[i] != '\\' || s[i + 1] != 'u') {
                        error = "invalid_unicode_surrogate";
                        return false;
                    }
                    i += 2;
                    unsigned low = 0;
                    if (!parse_hex4(s, i, low) || low < 0xdc00 || low > 0xdfff) {
                        error = "invalid_unicode_surrogate";
                        return false;
                    }
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                    error = "invalid_unicode_surrogate";
                    return false;
                }
                append_utf8(out, cp);
                break;
            }
            default:
                error = "invalid_escape";
                return false;
        }
    }
    error = "unterminated_string";
    return false;
}

bool parse_integer(const std::string &s, size_t &i, int64_t &out, std::string &error) {
    size_t start = i;
    bool negative = false;
    if (i < s.size() && s[i] == '-') {
        negative = true;
        ++i;
    }
    size_t digits = 0;
    unsigned long long value = 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
        unsigned d = static_cast<unsigned>(s[i] - '0');
        if (value > (static_cast<unsigned long long>(std::numeric_limits<int64_t>::max()) - d) / 10) {
            error = "integer_overflow";
            return false;
        }
        value = value * 10 + d;
        ++i;
        ++digits;
    }
    if (digits == 0) {
        error = "invalid_number";
        return false;
    }
    if (i < s.size() && (s[i] == '.' || s[i] == 'e' || s[i] == 'E')) {
        error = "unsupported_number";
        return false;
    }
    if (negative) {
        if (value > static_cast<unsigned long long>(std::numeric_limits<int64_t>::max()) + 1ull) {
            error = "integer_overflow";
            return false;
        }
        out = value == static_cast<unsigned long long>(std::numeric_limits<int64_t>::max()) + 1ull
                  ? std::numeric_limits<int64_t>::min()
                  : -static_cast<int64_t>(value);
    } else {
        if (value > static_cast<unsigned long long>(std::numeric_limits<int64_t>::max())) {
            error = "integer_overflow";
            return false;
        }
        out = static_cast<int64_t>(value);
    }
    (void) start;
    return true;
}

bool parse_value(const std::string &s, size_t &i, JsonValue &value, std::string &error) {
    skip_ws(s, i);
    if (i >= s.size()) {
        error = "unexpected_end";
        return false;
    }
    char c = s[i];
    if (c == '"') {
        value.type = JsonValue::Type::String;
        return parse_string(s, i, value.str, error);
    }
    if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
        value.type = JsonValue::Type::Integer;
        return parse_integer(s, i, value.integer, error);
    }
    if (s.compare(i, 4, "true") == 0) {
        value.type = JsonValue::Type::Bool;
        value.boolean = true;
        i += 4;
        return true;
    }
    if (s.compare(i, 5, "false") == 0) {
        value.type = JsonValue::Type::Bool;
        value.boolean = false;
        i += 5;
        return true;
    }
    if (s.compare(i, 4, "null") == 0) {
        value.type = JsonValue::Type::Null;
        i += 4;
        return true;
    }
    error = "unsupported_value";
    return false;
}

std::string join_field(const char *key, const std::string &value_json, bool &first) {
    std::string out;
    if (!first) out += ",";
    first = false;
    out += json_quote(key);
    out += ":";
    out += value_json;
    return out;
}

std::string state_array_entry(const ports::DiagnosticActionView &a) {
    bool first = true;
    std::string out = "{";
    out += join_field("id", json_quote(a.id), first);
    out += join_field("label", json_quote(a.label), first);
    out += join_field("kind", json_quote(a.kind), first);
    out += join_field("selected", json_bool(a.selected), first);
    out += join_field("focused", json_bool(a.focused), first);
    out += "}";
    return out;
}

void put_u16(std::vector<uint8_t> &out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xff));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xff));
}

void put_u32(std::vector<uint8_t> &out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xff));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xff));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xff));
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xff));
}

}  // namespace

bool parse_json_object(const std::string &line, JsonObject &out, std::string &error) {
    out.clear();
    error.clear();
    size_t i = 0;
    skip_ws(line, i);
    if (i >= line.size() || line[i] != '{') {
        error = "expected_object";
        return false;
    }
    ++i;
    skip_ws(line, i);
    if (i < line.size() && line[i] == '}') {
        ++i;
        skip_ws(line, i);
        if (i != line.size()) {
            error = "trailing_data";
            return false;
        }
        return true;
    }
    while (true) {
        skip_ws(line, i);
        std::string key;
        if (!parse_string(line, i, key, error)) return false;
        skip_ws(line, i);
        if (i >= line.size() || line[i] != ':') {
            error = "expected_colon";
            return false;
        }
        ++i;
        if (key.size() > 128) {
            error = "key_too_long";
            return false;
        }
        JsonValue value;
        if (!parse_value(line, i, value, error)) return false;
        out[key] = std::move(value);
        skip_ws(line, i);
        if (i >= line.size()) {
            error = "unterminated_object";
            return false;
        }
        if (line[i] == ',') {
            ++i;
            continue;
        }
        if (line[i] == '}') {
            ++i;
            break;
        }
        error = "expected_comma_or_brace";
        return false;
    }
    skip_ws(line, i);
    if (i != line.size()) {
        error = "trailing_data";
        return false;
    }
    return true;
}

std::string json_escape(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    static const char *hex = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(hex[(c >> 4) & 0xf]);
                    out.push_back(hex[c & 0xf]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

std::string json_quote(const std::string &s) { return "\"" + json_escape(s) + "\""; }

std::string json_bool(bool value) { return value ? "true" : "false"; }

std::string json_ok(int64_t id) {
    return "{\"id\":" + std::to_string(id) + ",\"ok\":true}";
}

std::string json_ok_fields(int64_t id, const std::string &fields) {
    std::string out = "{\"id\":" + std::to_string(id) + ",\"ok\":true";
    if (!fields.empty()) {
        out += ",";
        out += fields;
    }
    out += "}";
    return out;
}

std::string json_error(int64_t id, const std::string &code, const std::string &message) {
    return "{\"id\":" + std::to_string(id) + ",\"ok\":false,\"error\":" + json_quote(code) +
           ",\"message\":" + json_quote(message) + "}";
}

std::string json_state(const ports::DiagnosticState &s) {
    bool first = true;
    std::string out = "{";
    out += join_field("screen", json_quote(s.screen), first);
    out += join_field("modal", json_quote(s.modal), first);
    out += join_field("idle", json_bool(s.idle), first);
    out += join_field("busy", json_bool(s.busy), first);
    out += join_field("loading", json_bool(s.loading), first);
    out += join_field("busy_title", json_quote(s.busy_title), first);
    out += join_field("busy_detail", json_quote(s.busy_detail), first);
    out += join_field("has_error", json_bool(s.has_error), first);
    out += join_field("error_title", json_quote(s.error_title), first);
    out += join_field("error_message", json_quote(s.error_message), first);
    out += join_field("error_ok_label", json_quote(s.error_ok_label), first);

    {
        bool f = true;
        std::string focus = "{";
        focus += join_field("path", json_quote(s.focus.path), f);
        focus += join_field("kind", json_quote(s.focus.kind), f);
        focus += join_field("id", json_quote(s.focus.id), f);
        focus += join_field("label", json_quote(s.focus.label), f);
        focus += "}";
        out += join_field("focus", focus, first);
    }
    {
        std::string actions = "[";
        for (size_t i = 0; i < s.actions.size(); i++) {
            if (i) actions += ",";
            actions += state_array_entry(s.actions[i]);
        }
        actions += "]";
        out += join_field("actions", actions, first);
    }
    {
        bool f = true;
        std::string st = "{";
        st += join_field("resolution", std::to_string(s.settings.resolution), f);
        st += join_field("resolution_label", json_quote(s.settings.resolution_label), f);
        st += join_field("fps_mode", std::to_string(s.settings.fps_mode), f);
        st += join_field("fps_label", json_quote(s.settings.fps_label), f);
        st += join_field("bitrate", std::to_string(s.settings.bitrate), f);
        st += join_field("bitrate_label", json_quote(s.settings.bitrate_label), f);
        st += join_field("audio", std::to_string(s.settings.audio), f);
        st += join_field("audio_label", json_quote(s.settings.audio_label), f);
        st += join_field("locale", std::to_string(s.settings.locale), f);
        st += join_field("locale_label", json_quote(s.settings.locale_label), f);
        st += join_field("hud", std::to_string(s.settings.hud), f);
        st += join_field("layout", std::to_string(s.settings.layout), f);
        st += join_field("layout_label", json_quote(s.settings.layout_label), f);
        st += join_field("deadzone", std::to_string(s.settings.deadzone), f);
        st += join_field("deadzone_label", json_quote(s.settings.deadzone_label), f);
        st += join_field("logs", std::to_string(s.settings.logs), f);
        st += join_field("codec_profile", std::to_string(s.settings.codec_profile), f);
        st += join_field("codec_label", json_quote(s.settings.codec_label), f);
        st += join_field("prefer_ipv6", std::to_string(s.settings.prefer_ipv6), f);
        st += join_field("local_coop", std::to_string(s.settings.local_coop), f);
        st += join_field("region", json_quote(s.settings.region), f);
        st += join_field("region_bypass", json_quote(s.settings.region_bypass), f);
        st += "}";
        out += join_field("settings", st, first);
    }
    {
        bool f = true;
        std::string update = "{";
        update += join_field("current_version", json_quote(s.update.current_version), f);
        update += join_field("auto_check", json_bool(s.update.auto_check), f);
        update += join_field("checking", json_bool(s.update.checking), f);
        update += join_field("dialog", json_quote(s.update.dialog), f);
        update += join_field("latest_version", json_quote(s.update.latest_version), f);
        update += join_field("release_url", json_quote(s.update.release_url), f);
        update += join_field("toast_count", std::to_string(s.update.toast_count), f);
        update += join_field("toast_visible", json_bool(s.update.toast_visible), f);
        update += join_field("toast_text", json_quote(s.update.toast_text), f);
        update += "}";
        out += join_field("update", update, first);
    }
    {
        bool f = true;
        std::string stream = "{";
        stream += join_field("active", json_bool(s.stream.active), f);
        stream += join_field("streaming_screen", json_bool(s.stream.streaming_screen), f);
        stream += join_field("menu_open", json_bool(s.stream.menu_open), f);
        stream += join_field("pip", json_bool(s.stream.pip), f);
        stream += join_field("pip_live", json_bool(s.stream.pip_live), f);
        stream += join_field("pip_paused", json_bool(s.stream.pip_paused), f);
        stream += join_field("background", json_bool(s.stream.background), f);
        stream += join_field("cloud", json_bool(s.stream.cloud), f);
        stream += join_field("item", json_quote(s.stream.item), f);
        stream += join_field("region", json_quote(s.stream.region), f);
        stream += join_field("width", std::to_string(s.stream.width), f);
        stream += join_field("height", std::to_string(s.stream.height), f);
        stream += join_field("max_fps", std::to_string(s.stream.max_fps), f);
        stream += join_field("bitrate_cap_kbps", std::to_string(s.stream.bitrate_cap_kbps), f);
        stream += join_field("codec", json_quote(s.stream.codec), f);
        bool sf = true;
        std::string stats = "{";
        stats += join_field("video_frames", std::to_string(s.stream.video_frames), sf);
        stats += join_field("video_bytes", std::to_string(s.stream.video_bytes), sf);
        stats += join_field("keyframes", std::to_string(s.stream.keyframes), sf);
        stats += join_field("audio_packets", std::to_string(s.stream.audio_packets), sf);
        stats += join_field("video_queue_overflows", std::to_string(s.stream.video_queue_overflows), sf);
        stats += join_field("video_queue_oversize", std::to_string(s.stream.video_queue_oversize), sf);
        stats += join_field("audio_queue_drops", std::to_string(s.stream.audio_queue_drops), sf);
        stats += join_field("resync_dropped_frames", std::to_string(s.stream.resync_dropped_frames), sf);
        stats += join_field("resync_keyframe_requests", std::to_string(s.stream.resync_keyframe_requests), sf);
        stats += join_field("resync_keyframe_request_attempts",
                            std::to_string(s.stream.resync_keyframe_request_attempts), sf);
        stats += join_field("decoded_frames", std::to_string(s.stream.decoded_frames), sf);
        stats += join_field("decode_errors", std::to_string(s.stream.decode_errors), sf);
        stats += join_field("audio_dropped_samples", std::to_string(s.stream.audio_dropped_samples), sf);
        stats += join_field("audio_feed_errors", std::to_string(s.stream.audio_feed_errors), sf);
        stats += join_field("rtp_packets", std::to_string(s.stream.rtp_packets), sf);
        stats += join_field("rtp_lost", std::to_string(s.stream.rtp_lost), sf);
        stats += join_field("rtp_recovered", std::to_string(s.stream.rtp_recovered), sf);
        stats += join_field("rtp_nacks", std::to_string(s.stream.rtp_nacks), sf);
        stats += join_field("rtp_plis", std::to_string(s.stream.rtp_plis), sf);
        stats += "}";
        stream += join_field("stats", stats, f);
        stream += "}";
        out += join_field("stream", stream, first);
    }
    {
        bool f = true;
        std::string input = "{";
        std::string caps = "[";
        for (size_t i = 0; i < s.input.capabilities.size(); i++) {
            if (i) caps += ",";
            caps += json_quote(s.input.capabilities[i]);
        }
        caps += "]";
        input += join_field("capabilities", caps, f);
        input += join_field("physical_gamepad", json_bool(s.input.physical_gamepad), f);
        input += join_field("pad_name", json_quote(s.input.pad_name), f);
        input += join_field("transport", json_quote(s.input.transport), f);
        input += join_field("aggregation", json_quote(s.input.aggregation), f);
        input += join_field("physical_pads", std::to_string(s.input.physical_pads), f);
        input += join_field("local_coop", json_bool(s.input.local_coop), f);
        input += join_field("local_coop_requested", json_bool(s.input.local_coop_requested), f);
        input += join_field("local_coop_effective", json_bool(s.input.local_coop_effective), f);
        input += join_field("fallback_reason", json_quote(s.input.fallback_reason), f);
        input += join_field("pointer_active", json_bool(s.input.pointer_active), f);
        input += join_field("pointer_visible", json_bool(s.input.pointer_visible), f);
        input += join_field("pointer_x", std::to_string(s.input.pointer_x), f);
        input += join_field("pointer_y", std::to_string(s.input.pointer_y), f);
        input += join_field("virtual_input", json_bool(s.input.virtual_input), f);
        input += join_field("pending_virtual", std::to_string(s.input.pending_virtual), f);
        input += "}";
        out += join_field("input", input, first);
    }
    {
        bool f = true;
        std::string signin = "{";
        signin += join_field("waiting", json_bool(s.signin_waiting), f);
        signin += join_field("code_ready", json_bool(s.signin_code_ready), f);
        signin += join_field("seconds_left", std::to_string(s.signin_seconds_left), f);
        signin += join_field("error", json_quote(s.signin_error), f);
        signin += "}";
        out += join_field("signin", signin, first);
    }
    {
        bool f = true;
        std::string search = "{";
        search += join_field("query", json_quote(s.search_query), f);
        search += join_field("results", std::to_string(s.search_results), f);
        search += join_field("scroll_row", std::to_string(s.search_scroll_row), f);
        search += join_field("visible_rows", std::to_string(s.search_visible_rows), f);
        search += "}";
        out += join_field("search", search, first);
    }
    {
        bool f = true;
        std::string pair = "{";
        pair += join_field("can_pair", json_bool(s.pair_can_pair), f);
        pair += join_field("scanning", json_bool(s.pair_scanning), f);
        pair += join_field("busy", json_bool(s.pair_busy), f);
        pair += join_field("paired", std::to_string(s.pair_paired), f);
        pair += join_field("devices", std::to_string(s.pair_devices), f);
        pair += join_field("status", json_quote(s.pair_status), f);
        pair += "}";
        out += join_field("pair", pair, first);
    }
    {
        bool f = true;
        std::string device = "{";
        device += join_field("webos_release", json_quote(s.webos_release), f);
        device += join_field("modern_tv", json_bool(s.modern_tv), f);
        device += join_field("cloudgame_capable", json_bool(s.cloudgame_capable), f);
        device += "}";
        out += join_field("device", device, first);
    }
    out += "}";
    return out;
}

FrameStatus take_frame_line(std::string &buffer, size_t max_line_bytes, std::string &line) {
    size_t nl = buffer.find('\n');
    if (nl != std::string::npos) {
        if (nl > max_line_bytes) return FrameStatus::TooLarge;
        line = buffer.substr(0, nl);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        buffer.erase(0, nl + 1);
        return FrameStatus::Line;
    }
    if (buffer.size() > max_line_bytes) return FrameStatus::TooLarge;
    return FrameStatus::NeedMore;
}

std::string base64_encode(const uint8_t *data, size_t size) {
    static const char *table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((size + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= size) {
        uint32_t v = (static_cast<uint32_t>(data[i]) << 16) | (static_cast<uint32_t>(data[i + 1]) << 8) |
                     static_cast<uint32_t>(data[i + 2]);
        out.push_back(table[(v >> 18) & 0x3f]);
        out.push_back(table[(v >> 12) & 0x3f]);
        out.push_back(table[(v >> 6) & 0x3f]);
        out.push_back(table[v & 0x3f]);
        i += 3;
    }
    if (i < size) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < size) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        out.push_back(table[(v >> 18) & 0x3f]);
        out.push_back(table[(v >> 12) & 0x3f]);
        out.push_back(i + 1 < size ? table[(v >> 6) & 0x3f] : '=');
        out.push_back('=');
    }
    return out;
}

std::string base64_encode(const std::vector<uint8_t> &bytes) {
    return base64_encode(bytes.data(), bytes.size());
}

bool png_dimensions(const std::vector<uint8_t> &bytes, int &width, int &height) {
    width = 0;
    height = 0;
    if (bytes.size() < 24) return false;
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    for (int i = 0; i < 8; i++)
        if (bytes[static_cast<size_t>(i)] != sig[i]) return false;
    if (bytes[12] != 'I' || bytes[13] != 'H' || bytes[14] != 'D' || bytes[15] != 'R') return false;
    auto rd32 = [&](size_t off) -> uint32_t {
        return (static_cast<uint32_t>(bytes[off]) << 24) | (static_cast<uint32_t>(bytes[off + 1]) << 16) |
               (static_cast<uint32_t>(bytes[off + 2]) << 8) | static_cast<uint32_t>(bytes[off + 3]);
    };
    uint32_t w = rd32(16), h = rd32(20);
    if (w == 0 || h == 0 || w > 16384 || h > 16384) return false;
    width = static_cast<int>(w);
    height = static_cast<int>(h);
    return true;
}

std::vector<uint8_t> encode_bmp_rgba(const uint8_t *rgba, int width, int height) {
    if (!rgba || width <= 0 || height <= 0 || width > 16384 || height > 16384) return {};
    uint64_t data_size = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4ull;
    if (data_size > 64ull * 1024ull * 1024ull) return {};
    uint64_t file_size = 54 + data_size;
    if (file_size > 0xffffffffull) return {};
    std::vector<uint8_t> out;
    out.reserve(static_cast<size_t>(file_size));
    out.push_back('B');
    out.push_back('M');
    put_u32(out, static_cast<uint32_t>(file_size));
    put_u16(out, 0);
    put_u16(out, 0);
    put_u32(out, 54);
    put_u32(out, 40);
    put_u32(out, static_cast<uint32_t>(width));
    put_u32(out, static_cast<uint32_t>(height));
    put_u16(out, 1);
    put_u16(out, 32);
    put_u32(out, 0);
    put_u32(out, static_cast<uint32_t>(data_size));
    put_u32(out, 2835);
    put_u32(out, 2835);
    put_u32(out, 0);
    put_u32(out, 0);
    size_t row_bytes = static_cast<size_t>(width) * 4;
    for (int y = height - 1; y >= 0; --y) {
        const uint8_t *row = rgba + static_cast<size_t>(y) * row_bytes;
        size_t start = out.size();
        out.resize(start + row_bytes);
        uint8_t *dst = out.data() + start;
        for (int x = 0; x < width; x++) {
            const uint8_t *p = row + static_cast<size_t>(x) * 4;
            dst[x * 4 + 0] = p[2];
            dst[x * 4 + 1] = p[1];
            dst[x * 4 + 2] = p[0];
            dst[x * 4 + 3] = p[3];
        }
    }
    return out;
}

}  // namespace xs::diagnostics
