// Byte- and count-bounded LRU index used by Ui caches (no SDL).
#pragma once

#include <cstddef>
#include <list>
#include <unordered_map>
#include <vector>

namespace xs::ui {

template <typename Key>
class BoundedLru {
public:
    BoundedLru(size_t max_count, size_t max_bytes) : max_count_(max_count), max_bytes_(max_bytes) {}

    bool touch(const Key &key) {
        auto it = map_.find(key);
        if (it == map_.end()) return false;
        order_.splice(order_.begin(), order_, it->second.pos);
        return true;
    }

    bool contains(const Key &key) const { return map_.count(key) != 0; }

    // Inserts or updates `key` and evicts least-recently-used entries until both bounds hold.
    // Returns false without changing the index when a single entry exceeds max_bytes().
    bool put(const Key &key, size_t bytes, std::vector<Key> &evicted) {
        if (max_count_ == 0 || bytes > max_bytes_) return false;
        auto it = map_.find(key);
        if (it != map_.end()) {
            bytes_ -= it->second.bytes;
            it->second.bytes = bytes;
            bytes_ += bytes;
            order_.splice(order_.begin(), order_, it->second.pos);
        } else {
            order_.push_front(key);
            map_.emplace(key, Entry{bytes, order_.begin()});
            bytes_ += bytes;
        }
        while (map_.size() > max_count_ || bytes_ > max_bytes_) {
            auto last = std::prev(order_.end());
            if (*last == key) break;
            auto victim = map_.find(*last);
            if (victim == map_.end()) {
                order_.pop_back();
                continue;
            }
            evicted.push_back(*last);
            bytes_ -= victim->second.bytes;
            map_.erase(victim);
            order_.pop_back();
        }
        return true;
    }

    bool erase(const Key &key) {
        auto it = map_.find(key);
        if (it == map_.end()) return false;
        bytes_ -= it->second.bytes;
        order_.erase(it->second.pos);
        map_.erase(it);
        return true;
    }

    void clear(std::vector<Key> *removed = nullptr) {
        if (removed) {
            removed->reserve(removed->size() + order_.size());
            for (auto it = order_.rbegin(); it != order_.rend(); ++it) removed->push_back(*it);
        }
        order_.clear();
        map_.clear();
        bytes_ = 0;
    }

    size_t size() const { return map_.size(); }
    size_t bytes() const { return bytes_; }
    size_t max_count() const { return max_count_; }
    size_t max_bytes() const { return max_bytes_; }

private:
    struct Entry {
        size_t bytes = 0;
        typename std::list<Key>::iterator pos;
    };

    size_t max_count_;
    size_t max_bytes_;
    size_t bytes_ = 0;
    std::list<Key> order_;  // front = most recently used
    std::unordered_map<Key, Entry> map_;
};

}  // namespace xs::ui
