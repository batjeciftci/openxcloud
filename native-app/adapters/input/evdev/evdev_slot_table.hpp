// Pure deterministic controller slot assignment for EvdevGamepad: lowest free index 0..3,
// at most four pads, and one active path per slot.
#pragma once

#include <string>

namespace xs::evdev {

class DeviceSlotTable {
public:
    static constexpr int kMaxSlots = 4;

    int find(const std::string &path) const {
        for (int i = 0; i < kMaxSlots; i++)
            if (used_[i] && paths_[i] == path) return i;
        return -1;
    }

    // Returns the lowest free slot, or -1 when full or path is already connected.
    int admit(const std::string &path) {
        if (find(path) >= 0) return -1;
        for (int i = 0; i < kMaxSlots; i++) {
            if (used_[i]) continue;
            used_[i] = true;
            paths_[i] = path;
            return i;
        }
        return -1;
    }

    bool release(int index) {
        if (index < 0 || index >= kMaxSlots || !used_[index]) return false;
        used_[index] = false;
        paths_[index].clear();
        return true;
    }

    bool occupied(int index) const { return index >= 0 && index < kMaxSlots && used_[index]; }

    int count() const {
        int n = 0;
        for (bool used : used_) n += used ? 1 : 0;
        return n;
    }

private:
    bool used_[kMaxSlots] = {};
    std::string paths_[kMaxSlots];
};

}  // namespace xs::evdev
