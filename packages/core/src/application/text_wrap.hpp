// Pure UTF-8-aware text wrapping for wrapped UI copy, settings labels/values/help and dialogs.
#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace xs::application {

inline size_t utf8_first_codepoint_size(const std::string &s, size_t pos = 0) {
    if (pos >= s.size()) return 0;
    const unsigned char c = static_cast<unsigned char>(s[pos]);
    size_t len = 1;
    if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    return std::min(len, s.size() - pos);
}

inline void trim_last_utf8_codepoint(std::string &s) {
    if (s.empty()) return;
    size_t pos = s.size() - 1;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) --pos;
    s.erase(pos);
}

// Wraps text to lines no wider than max_w according to measure(candidate) in pixels.
// Empty text returns no lines. '\n' starts a new line; leading/trailing spaces per line are
// dropped and space runs collapse. An unbroken token wider than max_w splits on UTF-8
// boundaries, keeping a single wider-than-column codepoint intact instead of emitting invalid
// UTF-8. max_lines > 0 caps the result and sets *truncated when more content was dropped.
template <typename Measure>
std::vector<std::string> wrap_text_lines(const std::string &text, int max_w, Measure measure, int max_lines = 0,
                                         bool *truncated = nullptr) {
    if (truncated) *truncated = false;
    std::vector<std::string> lines;
    if (text.empty()) return lines;
    if (max_w <= 0) {
        lines.push_back(text);
        return lines;
    }
    auto emit = [&](std::string line) -> bool {
        if (max_lines > 0 && static_cast<int>(lines.size()) >= max_lines) {
            if (truncated) *truncated = true;
            return false;
        }
        lines.push_back(std::move(line));
        return true;
    };
    size_t pos = 0;
    for (;;) {
        const size_t eol = text.find('\n', pos);
        const std::string para = text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        std::string line;
        bool emitted_in_para = false;
        size_t i = 0;
        while (i < para.size()) {
            while (i < para.size() && para[i] == ' ') ++i;
            size_t j = i;
            while (j < para.size() && para[j] != ' ') ++j;
            if (j == i) break;
            std::string word = para.substr(i, j - i);
            i = j;
            while (!word.empty()) {
                std::string cand = line.empty() ? word : line + " " + word;
                if (measure(cand) <= max_w) {
                    line = std::move(cand);
                    word.clear();
                    break;
                }
                if (!line.empty()) {
                    if (!emit(line)) return lines;
                    emitted_in_para = true;
                    line.clear();
                    continue;
                }
                std::vector<size_t> boundaries{0};
                for (size_t p = 0; p < word.size();) {
                    p += utf8_first_codepoint_size(word, p);
                    boundaries.push_back(p);
                }
                size_t lo = 1, hi = boundaries.size() - 1;
                size_t best = 1;
                while (lo <= hi) {
                    const size_t mid = lo + (hi - lo) / 2;
                    if (measure(word.substr(0, boundaries[mid])) <= max_w) {
                        best = mid;
                        lo = mid + 1;
                    } else {
                        hi = mid - 1;
                    }
                }
                const size_t chunk_size = boundaries[best];
                std::string chunk = word.substr(0, chunk_size);
                if (!emit(chunk)) return lines;
                emitted_in_para = true;
                word.erase(0, chunk_size);
            }
        }
        if (!line.empty()) {
            if (!emit(line)) return lines;
        } else if (!emitted_in_para) {
            // A final newline only ends the previous line; dropping its empty tail when the
            // line cap is already full is not truncation.
            const bool trailing_newline_tail = eol == std::string::npos && pos == text.size();
            if (trailing_newline_tail && max_lines > 0 && static_cast<int>(lines.size()) >= max_lines) break;
            if (!emit(std::string())) return lines;
        }
        if (eol == std::string::npos) break;
        pos = eol + 1;
    }
    return lines;
}

inline int wrapped_text_height(int line_count, int line_height, int line_gap) {
    if (line_count <= 0) return 0;
    const int lh = std::max(0, line_height);
    const int gap = std::max(0, line_gap);
    return line_count * lh + (line_count - 1) * gap;
}

}  // namespace xs::application
