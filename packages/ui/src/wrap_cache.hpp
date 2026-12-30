// Pure byte-bounded wrapped-line cache used by screen text layout (no SDL).
#pragma once

#include <cstddef>
#include <list>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace xs::ui {

using WrappedLines = std::shared_ptr<const std::vector<std::string>>;

class WrappedLineCache {
public:
    static constexpr size_t kMaxEntries = 256;
    static constexpr size_t kMaxBytes = 2u * 1024u * 1024u;
    static constexpr size_t kMaxInputTextBytes = 4096;

    explicit WrappedLineCache(size_t max_entries = kMaxEntries, size_t max_bytes = kMaxBytes,
                              size_t max_input_text_bytes = kMaxInputTextBytes)
        : max_entries_(max_entries), max_bytes_(max_bytes), max_input_text_bytes_(max_input_text_bytes) {}

    WrappedLineCache(const WrappedLineCache &) = delete;
    WrappedLineCache &operator=(const WrappedLineCache &) = delete;

    // Retained weight: one key copy in Node (using capacity), the wrapped vector/line buffers
    // and the per-entry container/handle overhead. The lookup index stores a non-owning view only.
    static size_t entry_bytes(const std::string &key, const std::vector<std::string> &lines) {
        size_t bytes = key.capacity() + sizeof(std::string) + sizeof(WrappedLines) +
                       sizeof(std::vector<std::string>) + sizeof(std::string_view) + sizeof(size_t) +
                       2 * sizeof(void *) + lines.capacity() * sizeof(std::string);
        for (const auto &line : lines) bytes += line.capacity();
        return bytes;
    }

    WrappedLines find(const std::string &key) {
        auto it = index_.find(std::string_view(key));
        if (it == index_.end()) return {};
        auto node = it->second;
        order_.splice(order_.begin(), order_, node);
        return node->lines;
    }

    // Returns the stored lines, or null when the input exceeds the per-entry cap or the entry
    // itself exceeds the byte budget. Oversized results are returned to the caller uncached.
    WrappedLines insert(const std::string &key, const WrappedLines &lines, size_t input_text_bytes) {
        if (!lines || max_entries_ == 0 || input_text_bytes > max_input_text_bytes_) return {};
        auto existing = index_.find(std::string_view(key));
        std::list<Node>::iterator node;
        if (existing != index_.end()) {
            node = existing->second;
            bytes_ -= node->weight;
            node->lines = lines;
            node->weight = entry_bytes(node->key, *lines);
            if (node->weight > max_bytes_) {
                index_.erase(std::string_view(node->key));
                order_.erase(node);
                return {};
            }
            bytes_ += node->weight;
            order_.splice(order_.begin(), order_, node);
        } else {
            order_.push_front(Node{key, lines, 0});
            node = order_.begin();
            node->weight = entry_bytes(node->key, *lines);
            if (node->weight > max_bytes_) {
                order_.pop_front();
                return {};
            }
            index_.emplace(std::string_view(node->key), node);
            bytes_ += node->weight;
        }
        while (order_.size() > max_entries_ || bytes_ > max_bytes_) {
            auto last = std::prev(order_.end());
            if (order_.size() <= 1) break;
            index_.erase(std::string_view(last->key));
            bytes_ -= last->weight;
            order_.pop_back();
        }
        return node->lines;
    }

    size_t size() const { return order_.size(); }
    size_t bytes() const { return bytes_; }
    size_t max_entries() const { return max_entries_; }
    size_t max_bytes() const { return max_bytes_; }
    size_t max_input_text_bytes() const { return max_input_text_bytes_; }

private:
    struct Node {
        std::string key;
        WrappedLines lines;
        size_t weight = 0;
    };

    size_t max_entries_;
    size_t max_bytes_;
    size_t max_input_text_bytes_;
    size_t bytes_ = 0;
    std::list<Node> order_;  // front = most recently used; owns the single key copy
    std::unordered_map<std::string_view, std::list<Node>::iterator> index_;
};

}  // namespace xs::ui
