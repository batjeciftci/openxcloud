// Fault-tolerant TrueType font validation and directory search shared by Ui::Ui and host tests.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

#ifndef __STB_INCLUDE_STB_TRUETYPE_H__
#include "stb_truetype.h"
#endif

namespace xs::ui {

// Validates TrueType/OpenType/TTC headers and table directory bounds before calling stbtt_InitFont()
// so corrupt or truncated OEM font files cannot read past the buffer.
inline bool init_truetype_bytes(const std::string &data, stbtt_fontinfo &info) {
    if (data.size() < 12) return false;
    const auto *bytes = reinterpret_cast<const unsigned char *>(data.data());
    if (bytes[0] == 't' && bytes[1] == 't' && bytes[2] == 'c' && bytes[3] == 'f' && data.size() < 16) {
        return false;
    }
    const int offset = stbtt_GetFontOffsetForIndex(bytes, 0);
    if (offset < 0) return false;
    const size_t uoffset = static_cast<size_t>(offset);
    if (uoffset + 12 > data.size()) return false;
    const uint16_t num_tables =
        static_cast<uint16_t>((static_cast<uint16_t>(bytes[uoffset + 4]) << 8) | bytes[uoffset + 5]);
    if (uoffset + 12 + static_cast<size_t>(num_tables) * 16 > data.size()) return false;
    return stbtt_InitFont(&info, bytes, offset) != 0;
}

inline bool load_truetype_file(const std::string &path, std::string &data_out, stbtt_fontinfo &info_out,
                               std::string *error_out = nullptr) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error_out) *error_out = "cannot open font " + path;
        return false;
    }
    data_out.assign(std::istreambuf_iterator<char>(f), {});
    if (data_out.size() < 12) {
        data_out.clear();
        if (error_out) *error_out = "truncated font " + path;
        return false;
    }
    if (!init_truetype_bytes(data_out, info_out)) {
        data_out.clear();
        if (error_out) *error_out = "bad font " + path;
        return false;
    }
    return true;
}

// Searches font_dirs x names in priority order, skipping unreadable or corrupt font files.
template <typename OnSkip>
inline bool load_first_usable_font(const std::vector<std::string> &font_dirs,
                                   std::initializer_list<const char *> names,
                                   std::string &path_out, std::string &data_out,
                                   stbtt_fontinfo &info_out, OnSkip &&on_skip) {
    for (const auto &dir : font_dirs) {
        for (const char *n : names) {
            std::string path = dir + "/" + n;
            if (FILE *f = std::fopen(path.c_str(), "rb")) {
                std::fclose(f);
                std::string err;
                if (load_truetype_file(path, data_out, info_out, &err)) {
                    path_out = std::move(path);
                    return true;
                }
                on_skip(path, err);
            }
        }
    }
    return false;
}

}  // namespace xs::ui
