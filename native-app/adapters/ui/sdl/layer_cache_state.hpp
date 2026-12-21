// Pure residency state for the retained output layer; Ui owns the SDL target texture.
#pragma once

#include <cstdint>

namespace xs::ui {

struct LayerCacheState {
    uint64_t key = 0;
    bool valid = false;
    bool capturing = false;

    bool resident() const { return valid; }
    bool matches(uint64_t wanted) const { return valid && !capturing && key == wanted; }

    bool begin_capture(uint64_t wanted) {
        if (capturing) return false;
        key = wanted;
        valid = false;
        capturing = true;
        return true;
    }

    void finish_capture() {
        if (!capturing) return;
        capturing = false;
        valid = true;
    }

    void release() {
        if (capturing) return;
        key = 0;
        valid = false;
    }
};

}  // namespace xs::ui
