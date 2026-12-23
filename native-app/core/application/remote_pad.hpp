// TV remote virtual pad while streaming. Real key edges pass through immediately so rapid
// repeated taps keep their release gap; one-shot virtual actions hold briefly then flush.
#pragma once

#include <cstdint>

namespace xs::application {

class RemotePad {
public:
    static constexpr int64_t kTapHoldUs = 150000;

    uint16_t key_down(uint16_t bit) {
        buttons_ &= static_cast<uint16_t>(~pending_release_);
        pending_release_ = 0;
        buttons_ |= bit;
        return buttons_;
    }

    uint16_t key_up(uint16_t bit) {
        pending_release_ &= static_cast<uint16_t>(~bit);
        buttons_ &= static_cast<uint16_t>(~bit);
        return buttons_;
    }

    uint16_t tap(uint16_t bit, int64_t now_us) {
        buttons_ = key_down(bit);
        pending_release_ = bit;
        for (int b = 0; b < 16; b++)
            if (bit & (1u << b)) release_at_us_[b] = now_us + kTapHoldUs;
        return buttons_;
    }

    bool flush(int64_t now_us, uint16_t &buttons) {
        uint16_t due = 0;
        for (int b = 0; b < 16; b++)
            if ((pending_release_ & (1u << b)) && now_us >= release_at_us_[b]) due |= static_cast<uint16_t>(1u << b);
        if (!due) return false;
        pending_release_ &= static_cast<uint16_t>(~due);
        buttons_ &= static_cast<uint16_t>(~due);
        buttons = buttons_;
        return true;
    }

    void clear() {
        buttons_ = 0;
        pending_release_ = 0;
    }

    bool pending() const { return pending_release_ != 0; }
    uint16_t buttons() const { return buttons_; }

    // Milliseconds until the earliest pending virtual release, -1 when none, 0 when due.
    int64_t release_remaining_ms(int64_t now_us) const {
        bool found = false;
        int64_t earliest = 0;
        for (int b = 0; b < 16; b++) {
            if (!(pending_release_ & (1u << b))) continue;
            if (!found || release_at_us_[b] < earliest) {
                earliest = release_at_us_[b];
                found = true;
            }
        }
        if (!found) return -1;
        if (earliest <= now_us) return 0;
        return (earliest - now_us + 999) / 1000;
    }

private:
    uint16_t buttons_ = 0;
    uint16_t pending_release_ = 0;
    int64_t release_at_us_[16] = {};
};

}  // namespace xs::application
