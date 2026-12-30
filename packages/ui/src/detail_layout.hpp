// Pure header-only layout geometry and focus policy for Screen::GameDetail.
// Zero SDL or OS headers; shared by rendering, pointer hit-testing and host tests.
#pragma once

#include <algorithm>

namespace xs::screens::detail_focus {
constexpr int kPlay = 0;
constexpr int kFavorite = 1;
constexpr int kBack = 2;
constexpr int kCast = 3;
constexpr int kCount = 4;
}  // namespace xs::screens::detail_focus

namespace xs::screens::detail_layout {

struct Rect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    bool contains(int px, int py) const {
        return w > 0 && h > 0 && px >= x && px < x + w && py >= y && py < y + h;
    }

    bool overlaps(const Rect &o) const {
        return x < o.x + o.w && x + w > o.x && y < o.y + o.h && y + h > o.y;
    }
};

struct ActionButtons {
    Rect play;
    Rect favorite;
    Rect back;
};

inline int initial_focus(bool cloud_playable) {
    return cloud_playable ? detail_focus::kPlay : detail_focus::kBack;
}

inline int normalize_focus(int current, bool cloud_playable, bool can_cast) {
    if (current == detail_focus::kCast && (!cloud_playable || !can_cast)) {
        return initial_focus(cloud_playable);
    }
    return current;
}

inline int move_focus(int current, int dir, bool cloud_playable = false, bool can_cast = false) {
    if (cloud_playable && can_cast) {
        // Horizontal order: Play (0) <-> Favorite (1) <-> Cast (3).
        if (dir < 0) {
            if (current == detail_focus::kCast) return detail_focus::kFavorite;
            return detail_focus::kPlay;
        }
        if (dir > 0) {
            if (current == detail_focus::kPlay) return detail_focus::kFavorite;
            return detail_focus::kCast;
        }
        return (current == detail_focus::kPlay || current == detail_focus::kFavorite ||
                current == detail_focus::kCast)
                   ? current
                   : detail_focus::kPlay;
    }
    const int max_focus = cloud_playable ? detail_focus::kFavorite : detail_focus::kBack;
    const int cur = std::clamp(current, 0, max_focus);
    if (dir < 0) return std::max(0, cur - 1);
    if (dir > 0) return std::min(max_focus, cur + 1);
    return cur;
}

inline ActionButtons compute_buttons(int x, int y, int play_w, int favorite_w, int back_w, int height,
                                     int gap) {
    ActionButtons out;
    out.play = {x, y, play_w, height};
    out.favorite = {x + play_w + gap, y, favorite_w, height};
    out.back = {x + play_w + gap + favorite_w + gap, y, back_w, height};
    return out;
}

}  // namespace xs::screens::detail_layout
