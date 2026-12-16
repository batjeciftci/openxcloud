// Wire framing and JSON helpers for the local diagnostics adapter (no OS headers).
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "core/ports/diagnostics_port.hpp"

namespace xs::diagnostics {

constexpr size_t kDefaultLogLimit = 100;

struct JsonValue {
    enum class Type { String, Integer, Bool, Null };
    Type type = Type::Null;
    std::string str;
    int64_t integer = 0;
    bool boolean = false;

    bool is_string() const { return type == Type::String; }
    bool is_integer() const { return type == Type::Integer; }
    bool is_bool() const { return type == Type::Bool; }
};

using JsonObject = std::map<std::string, JsonValue>;

// Parses one flat JSON object request (string/int/bool/null values; nested values rejected).
bool parse_json_object(const std::string &line, JsonObject &out, std::string &error);

std::string json_escape(const std::string &s);
std::string json_quote(const std::string &s);
std::string json_bool(bool value);
std::string json_ok(int64_t id);
std::string json_ok_fields(int64_t id, const std::string &fields);
std::string json_error(int64_t id, const std::string &code, const std::string &message);
std::string json_state(const ports::DiagnosticState &state);

enum class FrameStatus { NeedMore, Line, TooLarge };

// Extracts one newline-delimited frame. Oversized lines are rejected without erasing the buffer.
FrameStatus take_frame_line(std::string &buffer, size_t max_line_bytes, std::string &line);

std::string base64_encode(const uint8_t *data, size_t size);
std::string base64_encode(const std::vector<uint8_t> &bytes);

// PNG IHDR dimensions; false when the bytes are not a PNG or are truncated.
bool png_dimensions(const std::vector<uint8_t> &bytes, int &width, int &height);

// Encodes RGBA8888 pixels as a bottom-up 32-bit BMP (BGRA bytes, alpha preserved at byte 3).
std::vector<uint8_t> encode_bmp_rgba(const uint8_t *rgba, int width, int height);

}  // namespace xs::diagnostics
