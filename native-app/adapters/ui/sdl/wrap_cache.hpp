// Pure byte-bounded wrapped-line cache used by screen text layout (no SDL).
#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "adapters/ui/sdl/bounded_lru.hpp"

namespace xs::ui {

using WrappedLines = std::shared_ptr<const std::vector<std::string>>;

class WrappedLineCache {
public:
    static constexpr size_t kMaxEntries = 256;
    static constexpr size_t kMaxBytes = 2u * 1024u * 1024u;
    static constexpr size_t kMaxInputTextBytes = 4096;

    explicit WrappedLineCache(size_t max_entries = kMaxEntries, size_t max_bytes = kMaxBytes,
                              size_t max_input_text_bytes = kMaxInputTextBytes)
        : max_input_text_bytes_(max_input_text_bytes), lru_(max_entries, max_bytes) {}

    static size_t entry_bytes(const std::string &key, const std::vector<std::string> &lines) {
        size_t bytes = key.size() + sizeof(WrappedLines);
        for (const auto &line : lines) bytes += line.size() + sizeof(std::string);
        return bytes;
    }

    WrappedLines find(const std::string &key) {
        auto it = entries_.find(key);
        if (it == entries_.end()) return {};
        lru_.touch(key);
        return it->second;
    }

    // Returns the stored lines, or null when the input exceeds the per-entry cap or the entry
    // itself exceeds the byte budget. Oversized results are returned to the caller uncached.
    WrappedLines insert(const std::string &key, const WrappedLines &lines, size_t input_text_bytes) {
        if (!lines || input_text_bytes > max_input_text_bytes_) return {};
        const size_t bytes = entry_bytes(key, *lines);
        std::vector<std::string> evicted;
        if (!lru_.put(key, bytes, evicted)) return {};
        for (const auto &old : evicted) entries_.erase(old);
        entries_[key] = lines;
        return lines;
    }

    size_t size() const { return entries_.size(); }
    size_t bytes() const { return lru_.bytes(); }
    size_t max_entries() const { return lru_.max_count(); }
    size_t max_bytes() const { return lru_.max_bytes(); }
    size_t max_input_text_bytes() const { return max_input_text_bytes_; }

private:
    size_t max_input_text_bytes_;
    BoundedLru<std::string> lru_;
    std::unordered_map<std::string, WrappedLines> entries_;
};

}  // namespace xs::ui
