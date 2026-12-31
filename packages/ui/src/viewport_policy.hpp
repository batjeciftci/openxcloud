// Pure logical viewport sizing and physical-to-logical safe-area inset conversion.
// Pure C++17: zero SDL or platform headers; host-testable.
#pragma once

#include <algorithm>
#include <cmath>

#include "ports/platform_port.hpp"

namespace xs::ui {

struct SafeInsets {
    int top = 0;
    int right = 0;
    int bottom = 0;
    int left = 0;

    bool operator==(const SafeInsets &o) const {
        return top == o.top && right == o.right && bottom == o.bottom && left == o.left;
    }
    bool operator!=(const SafeInsets &o) const { return !(*this == o); }
};

struct LogicalViewport {
    int width = 1920;
    int height = 1080;
    bool portrait = false;
    bool compact = false;
};

enum class LayoutMode { Tv, TabletLandscape, TabletPortrait, PhoneLandscape, PhonePortrait };

// Computes the SDL logical canvas size for the active form factor, physical output dimensions,
// and user UI scale percentage (0 or 100 = Auto/default; otherwise clamped to [85, 130]).
// Auto/100% preserves exact byte-for-byte parity (TV 1920x1080, Phone short_edge=720, Tablet=1080).
// Explicit non-100% scales shrink/expand the logical canvas (e.g. 130% -> smaller logical canvas ->
// larger physical UI elements on handhelds, phones, tablets, and TVs).
inline LogicalViewport compute_logical_viewport(ports::FormFactor ff, int out_w, int out_h,
                                                int ui_scale_pct = 100) {
    const bool scaled = (ui_scale_pct != 0 && ui_scale_pct != 100);
    if (!scaled) {
        if (ff == ports::FormFactor::Tv || out_w <= 0 || out_h <= 0) {
            return {1920, 1080, false, false};
        }
        const bool portrait = out_h > out_w;
        const bool is_phone = (ff == ports::FormFactor::Phone);
        const int short_edge = is_phone ? 720 : 1080;
        auto even_round = [](double v) {
            const int n = std::max(320, static_cast<int>(std::lround(v)));
            return n + (n & 1);
        };
        if (portrait) {
            const double aspect = std::clamp(static_cast<double>(out_h) / static_cast<double>(out_w), 1.0, 3.0);
            return {short_edge, even_round(static_cast<double>(short_edge) * aspect), true, is_phone};
        }
        const double aspect = std::clamp(static_cast<double>(out_w) / static_cast<double>(out_h), 1.0, 3.0);
        return {even_round(static_cast<double>(short_edge) * aspect), short_edge, false, is_phone};
    }

    const int pct = std::clamp(ui_scale_pct, 85, 130);
    auto nearest_even = [](double v) {
        const int n = static_cast<int>(std::lround(v / 2.0)) * 2;
        return std::max(320, n);
    };
    if (ff == ports::FormFactor::Tv || out_w <= 0 || out_h <= 0) {
        const int short_edge = nearest_even(1080.0 * 100.0 / static_cast<double>(pct));
        const int width = nearest_even(static_cast<double>(short_edge) * (16.0 / 9.0));
        return {width, short_edge, false, false};
    }
    const bool portrait = out_h > out_w;
    const bool is_phone = (ff == ports::FormFactor::Phone);
    const int base_short_edge = is_phone ? 720 : 1080;
    const int short_edge = nearest_even(static_cast<double>(base_short_edge) * 100.0 / static_cast<double>(pct));
    if (portrait) {
        const double aspect = std::clamp(static_cast<double>(out_h) / static_cast<double>(out_w), 1.0, 3.0);
        return {short_edge, nearest_even(static_cast<double>(short_edge) * aspect), true, is_phone};
    }
    const double aspect = std::clamp(static_cast<double>(out_w) / static_cast<double>(out_h), 1.0, 3.0);
    return {nearest_even(static_cast<double>(short_edge) * aspect), short_edge, false, is_phone};
}

// Pure vertical geometry for TV / TabletLandscape Home screen.
// Exact 1080p reference coordinates when logical_h == 1080; adapts cleanly for scaled heights
// (e.g. 830px at 130% or 1270px at 85%) so focused lower shelf never clips off the bottom edge.
struct HomeTvVerticalLayout {
    int jump_heading_y = 432;
    int jump_cards_y = 496;
    int lower_tiles_y = 812;
    int scroll_y = 0;
};

inline HomeTvVerticalLayout compute_home_tv_vertical_layout(int logical_h, int jump_h, int lower_h,
                                                            bool lower_focused) {
    HomeTvVerticalLayout out;
    if (logical_h == 1080) {
        out.scroll_y = lower_focused ? 200 : 0;
        return out;
    }
    if (logical_h < 1080) {
        out.jump_heading_y = std::max(152, logical_h * 432 / 1080);
        out.jump_cards_y = out.jump_heading_y + 64;
        out.lower_tiles_y = out.jump_cards_y + std::max(120, jump_h) + 36;
    }
    if (lower_focused) {
        const int target_bottom = std::max(240, logical_h - 48);
        out.scroll_y = std::max(0, out.lower_tiles_y + std::max(0, lower_h) - target_bottom);
    }
    return out;
}

// Pure horizontal geometry for TV / TabletLandscape Home screen (shared across draw, backdrop key,
// and artwork visibility so scaled widths 85%/115%/130% never drift).
struct HomeTvHorizontalMetrics {
    int margin_x = 80;
    int cw = 1760;
    int jump_w = 280;
    int lower_w = 724;
    int lower_h = 407;
};

inline HomeTvHorizontalMetrics compute_home_tv_horizontal_metrics(int logical_w, SafeInsets safe = {}) {
    constexpr int kHomeMargin = 80;
    constexpr int kHomeColumns = 6;
    constexpr int kJumpCardW = 280;
    constexpr int kJumpGap = 16;
    constexpr int kLowerCardW = 724;
    constexpr int kLowerCardH = 407;
    constexpr int kLowerGap = 16;
    constexpr int kRowBaseW = kHomeColumns * kJumpCardW + (kHomeColumns - 1) * kJumpGap;  // 1760

    HomeTvHorizontalMetrics out;
    const int m_l = kHomeMargin + safe.left;
    const int m_r = kHomeMargin + safe.right;
    const int avail_w = std::max(320, logical_w - m_l - m_r);
    out.margin_x = (avail_w > kRowBaseW) ? (m_l + (avail_w - kRowBaseW) / 2) : m_l;
    out.cw = std::min(avail_w, kRowBaseW);
    out.jump_w = (out.cw >= kRowBaseW)
                     ? kJumpCardW
                     : std::max(140, (out.cw - (kHomeColumns - 1) * kJumpGap) / kHomeColumns);
    out.lower_w = (out.cw >= kRowBaseW) ? kLowerCardW : std::max(320, (out.cw - kLowerGap) / 2);
    out.lower_h = (out.cw >= kRowBaseW) ? kLowerCardH : (out.lower_w * 9 / 16);
    return out;
}

// Pure responsive vertical sizing for PhoneLandscape Home so Jump Back In and lower shelf both fit
// on short landscape viewports (e.g. PhoneLandscape 130% H=554 with notch/gesture safe insets).
struct PhoneLandscapeHomeHeights {
    int jump_card_h = 220;
    int lower_gap = 18;
    int lower_heading_gap = 12;
    int lower_card_h = 220;
    bool lower_visible = true;
};

inline PhoneLandscapeHomeHeights compute_phone_landscape_home_heights(int logical_h, int cards_y,
                                                                      int bottom_lim, int heading_lh) {
    PhoneLandscapeHomeHeights out;
    const int avail_v = bottom_lim - cards_y;
    if (logical_h >= 640) {
        const int lower_y = cards_y + out.jump_card_h + out.lower_gap + heading_lh + out.lower_heading_gap;
        const int avail_lower = bottom_lim - lower_y;
        out.lower_visible = avail_lower >= 100;
        out.lower_card_h = out.lower_visible ? std::min(220, avail_lower) : 0;
        return out;
    }
    out.lower_gap = 12;
    out.lower_heading_gap = 8;
    const int overhead = out.lower_gap + heading_lh + out.lower_heading_gap;
    const int budget = std::max(0, avail_v - overhead);
    // Split available vertical budget cleanly so both rows stay >= 100px whenever budget >= 200px.
    if (budget >= 200) {
        out.jump_card_h = std::clamp(budget * 48 / 100, 100, 220);
    } else {
        out.jump_card_h = std::clamp(avail_v / 2, 88, 220);
    }
    const int lower_y = cards_y + out.jump_card_h + overhead;
    const int avail_lower = bottom_lim - lower_y;
    out.lower_visible = avail_lower >= 80;
    out.lower_card_h = out.lower_visible ? std::min(220, avail_lower) : 0;
    return out;
}

// Pure vertical geometry for TV / TabletLandscape GameDetail screen.
// Exact 1080p reference coordinates when logical_h >= 1080; shifts cleanly upward at scaled heights
// (e.g. 830px at 130% / 940px at 115%) so title, CTAs, rating card, About, and Capabilities all fit.
struct DetailTvVerticalLayout {
    int title_bottom_y = 444;
    int publisher_y = 456;
    int meta_y = 508;
    int buttons_y = 574;
    int buttons_h = 95;
    int rating_card_y = 478;
    int rating_card_h = 191;
    int lower_y = 734;
    int max_title_fs = 96;
};

inline DetailTvVerticalLayout compute_detail_tv_vertical_layout(int logical_h) {
    DetailTvVerticalLayout out;
    if (logical_h >= 1080 || logical_h <= 0) return out;
    const int shift = std::min(160, (1080 - logical_h) * 65 / 100);
    out.title_bottom_y -= shift;
    out.publisher_y -= shift;
    out.meta_y -= shift;
    out.buttons_y -= shift;
    out.rating_card_y -= shift;
    out.lower_y -= shift;
    if (logical_h < 900) out.max_title_fs = 72;
    return out;
}

struct DetailTitleFit {
    int font_size = 96;
    int shown_lines = 1;
    int title_y = 150;
    int block_h = 96;
};

// Steps title font size down until the wrapped title fits cleanly inside [min_y, dv.title_bottom_y]
// (at most 2 lines) across text_scale 0..2 so line 2 never collides with publisher_y.
template <typename MeasureFn>
inline DetailTitleFit compute_detail_tv_title_fit(int logical_h, const DetailTvVerticalLayout &dv,
                                                  MeasureFn &&measure_lines_and_lh) {
    const int min_y = logical_h < 1080 ? 140 : 150;
    const int max_h = std::max(40, dv.title_bottom_y - min_y);
    constexpr int kTitleGap = 6;
    constexpr int kCandidates[] = {96, 76, 64, 54, 46, 40, 34, 28};

    DetailTitleFit best;
    for (int cand : kCandidates) {
        if (cand > dv.max_title_fs) continue;
        int lines = 1;
        int lh = cand;
        measure_lines_and_lh(cand, lines, lh);
        const int shown = std::clamp(lines, 1, 2);
        const int block_h = shown * lh + std::max(0, shown - 1) * kTitleGap;
        best.font_size = cand;
        best.shown_lines = shown;
        best.block_h = block_h;
        best.title_y = std::max(min_y, dv.title_bottom_y - block_h);
        if (lines <= 2 && block_h <= max_h) {
            return best;
        }
    }
    return best;
}

// Single-source TV Search On-Screen Keyboard & preview row geometry.
// Preserves exact 1080p TV coordinates when logical_h >= 900; compacts OSK height on 130% H=830
// so the preview poster row fits cleanly above the bottom edge.
struct TvSearchOskLayout {
    bool compact_h = false;
    int osk_y = 214;
    int pad_y = 20;
    int key_gap = 10;
    int key_h = 62;
    int osk_h = 318;
    int section_y = 560;
    int header_h = 56;
};

inline TvSearchOskLayout compute_tv_search_osk_layout(int logical_h) {
    TvSearchOskLayout out;
    if (logical_h >= 900 || logical_h <= 0) {
        return out;
    }
    out.compact_h = true;
    out.osk_y = 206;
    out.pad_y = 12;
    out.key_gap = 8;
    out.key_h = 46;
    out.osk_h = out.pad_y * 2 + 4 * out.key_h + 3 * out.key_gap;  // 232
    out.section_y = out.osk_y + out.osk_h + 14;                    // 452
    out.header_h = 44;                                             // grid starts at 496
    return out;
}

// Pure layout & scroll-to-focus math for in-stream menu drawer rows.
// Exact 1080p TV coordinates when ph >= 820; compact when ph < 820; clips & scrolls cleanly inside
// [rows_y0, footer_top - 4] when ph < 600 (e.g. PhoneLandscape 130% 1232x554 with safe insets).
struct StreamMenuRowsLayout {
    bool compact_h = false;
    bool ultra_compact = false;
    bool scrollable = false;
    int footer_h = 104;
    int footer_top = 0;
    int rows_y0 = 0;
    int clip_bottom = 0;
    int row_h = 66;
    int row_gap = 8;
    int content_h = 0;
    int avail_h = 0;
    int scroll_y = 0;
};

inline StreamMenuRowsLayout compute_stream_menu_rows_layout(int py, int ph, int row_count, int focus) {
    StreamMenuRowsLayout out;
    const int n = std::max(1, row_count);
    out.compact_h = (ph < 820);
    out.ultra_compact = (ph < 600);
    out.footer_h = out.ultra_compact ? 60 : (out.compact_h ? 72 : 104);
    out.footer_top = py + ph - out.footer_h;
    out.rows_y0 = py + (out.ultra_compact ? 140 : (out.compact_h ? 156 : 214));
    out.clip_bottom = std::max(out.rows_y0 + 36, out.footer_top - 6);
    out.avail_h = std::max(36, out.clip_bottom - out.rows_y0);
    out.row_gap = out.ultra_compact ? 4 : (out.compact_h ? 5 : 8);

    const int max_row_h = 66;
    const int min_row_h = out.ultra_compact ? 38 : 36;
    const int fit_h = (out.avail_h - (n - 1) * out.row_gap) / n;
    if (fit_h >= min_row_h) {
        out.row_h = std::min(max_row_h, fit_h);
        out.content_h = n * out.row_h + (n - 1) * out.row_gap;
        out.scrollable = false;
        out.scroll_y = 0;
        return out;
    }

    out.row_h = min_row_h;
    out.content_h = n * out.row_h + (n - 1) * out.row_gap;
    out.scrollable = (out.content_h > out.avail_h);
    const int max_scroll = std::max(0, out.content_h - out.avail_h);
    if (out.scrollable && focus >= 0 && focus < n) {
        const int pitch = out.row_h + out.row_gap;
        const int item_top = focus * pitch;
        const int item_bot = item_top + out.row_h;
        int s = 0;
        if (item_bot > out.avail_h) {
            s = item_bot - out.avail_h;
        }
        out.scroll_y = std::clamp(s, 0, max_scroll);
    }
    return out;
}

// Pure layout & scroll-to-focus math for Home Guide drawer primary tab rows.
// Exact 1080p TV metrics when ph >= 820; compact when ph < 820; scrolls cleanly inside
// [list_top_y, bottom_div_y - 4] when ph < 600 so all 5 nav rows stay reachable & visible.
struct GuideRowsLayout {
    bool compact_h = false;
    bool ultra_compact = false;
    bool scrollable = false;
    int bottom_div_y = 0;
    int list_top_y = 0;
    int clip_bottom = 0;
    int avail_h = 0;
    int row_gap = 12;
    int profile_h = 72;
    int last_played_h = 92;
    int nav_h = 76;
    int content_h = 0;
    int scroll_y = 0;
};

// focused_slot: 0 = Profile, 1 = LastPlayed (if has_last_played), next 5 = navs (Home..Search);
// negative or >= total_slots means focus is on tabs or bottom dock (keeps scroll at 0).
inline GuideRowsLayout compute_guide_rows_layout(int py, int ph, bool has_last_played, int focused_slot) {
    GuideRowsLayout out;
    out.compact_h = (ph < 820);
    out.ultra_compact = (ph < 600);
    out.bottom_div_y = py + ph - (out.ultra_compact ? 64 : (out.compact_h ? 76 : 104));
    out.list_top_y = py + (out.ultra_compact ? 118 : (out.compact_h ? 132 : 184));
    out.clip_bottom = std::max(out.list_top_y + 44, out.bottom_div_y - 4);
    out.avail_h = std::max(44, out.clip_bottom - out.list_top_y);
    out.row_gap = out.ultra_compact ? 5 : (out.compact_h ? 6 : 12);
    out.profile_h = out.ultra_compact ? 46 : (out.compact_h ? 56 : 72);
    out.last_played_h = out.ultra_compact ? 52 : (out.compact_h ? 62 : 92);

    const int header_used = out.profile_h + out.row_gap +
                            (has_last_played ? (out.last_played_h + out.row_gap) : 0);
    const int default_nav_h = has_last_played ? 70 : 76;
    if (!out.ultra_compact) {
        const int avail_nav_h = std::max(44 * 5, (out.bottom_div_y - 10 - out.list_top_y) - header_used);
        const int fitted = (avail_nav_h - 4 * out.row_gap) / 5;
        out.nav_h = out.compact_h ? std::clamp(fitted, 44, default_nav_h) : default_nav_h;
    } else {
        out.nav_h = 44;
    }

    const int nav_block = 5 * out.nav_h + 4 * out.row_gap;
    out.content_h = header_used + nav_block;
    out.scrollable = (out.content_h > out.avail_h);
    if (!out.scrollable) return out;

    const int total_slots = (has_last_played ? 2 : 1) + 5;
    if (focused_slot < 0 || focused_slot >= total_slots) return out;

    int cur_y = 0;
    int foc_y = 0;
    int foc_h = out.profile_h;
    for (int slot = 0; slot < total_slots; ++slot) {
        int h = out.nav_h;
        if (slot == 0) h = out.profile_h;
        else if (has_last_played && slot == 1) h = out.last_played_h;
        if (slot == focused_slot) {
            foc_y = cur_y;
            foc_h = h;
            break;
        }
        cur_y += h + out.row_gap;
    }
    const int max_scroll = std::max(0, out.content_h - out.avail_h);
    int s = 0;
    if (foc_y + foc_h > out.avail_h) {
        s = foc_y + foc_h - out.avail_h;
    }
    out.scroll_y = std::clamp(s, 0, max_scroll);
    return out;
}

// Pure layout & scroll-to-focus math for right-anchored Profile drawer.
// Exact 1080p TV coordinates when ph >= 820; clips & scrolls cleanly on short viewports (ph < 600)
// so every saved account and action row stays visible inside the sheet with zero overflow.
struct ProfileRowsLayout {
    bool compact_h = false;
    bool tight_multi = false;
    bool ultra_compact = false;
    bool scrollable = false;
    int div_y = 0;
    int list_top = 0;
    int list_bottom = 0;
    int avail_h = 0;
    int row_h = 64;
    int row_gap = 10;
    int switch_header_h = 34;
    int divider_step = 14;
    int content_h = 0;
    int scroll_y = 0;
};

// focused_visual_idx: [0..visible_switch_accounts-1] switch accounts,
// [visible_switch_accounts] Add account (when can_add_account), followed by 5 action rows.
inline ProfileRowsLayout compute_profile_rows_layout(int py, int ph, int visible_switch_accounts,
                                                     bool can_add_account, int focused_visual_idx) {
    ProfileRowsLayout out;
    const int vis_accts = std::max(0, visible_switch_accounts);
    const bool has_others = vis_accts > 0;
    out.compact_h = (ph < 820);
    out.ultra_compact = (ph < 600);
    out.tight_multi = out.compact_h && has_others;
    out.div_y = py + (out.ultra_compact ? 124 : (out.tight_multi ? 148 : (out.compact_h ? 168 : 270)));
    out.list_top = out.div_y + (out.ultra_compact ? 6 : (out.tight_multi ? 8 : (out.compact_h ? 12 : 16)));
    out.list_bottom = py + ph - (out.ultra_compact ? 10 : 14);
    out.avail_h = std::max(44, out.list_bottom - out.list_top);
    out.row_gap = out.ultra_compact ? 4 : (out.tight_multi ? 4 : (out.compact_h ? 6 : (has_others ? 8 : 10)));
    out.row_h = out.ultra_compact ? 40 : (out.tight_multi ? 44 : (out.compact_h ? 48 : (has_others ? 56 : 64)));
    out.switch_header_h = (out.ultra_compact || out.tight_multi) ? 24 : 34;
    out.divider_step = out.ultra_compact ? 10 : 14;

    int cur_y = 0;
    int foc_y = -1;
    int visual_idx = 0;
    if (has_others) {
        cur_y += out.switch_header_h;
        for (int i = 0; i < vis_accts; ++i) {
            if (visual_idx == focused_visual_idx) foc_y = cur_y;
            cur_y += out.row_h + out.row_gap;
            ++visual_idx;
        }
    }
    if (can_add_account) {
        if (visual_idx == focused_visual_idx) foc_y = cur_y;
        cur_y += out.row_h + out.row_gap;
        ++visual_idx;
    }
    if (has_others || can_add_account) {
        cur_y += out.divider_step;
    }
    for (int i = 0; i < 5; ++i) {
        if (visual_idx == focused_visual_idx) foc_y = cur_y;
        cur_y += out.row_h + (i + 1 < 5 ? out.row_gap : 0);
        ++visual_idx;
    }
    out.content_h = cur_y;
    out.scrollable = (out.content_h > out.avail_h);
    if (out.scrollable && foc_y >= 0) {
        const int max_scroll = std::max(0, out.content_h - out.avail_h);
        int s = 0;
        if (foc_y + out.row_h > out.avail_h) {
            s = foc_y + out.row_h - out.avail_h;
        }
        out.scroll_y = std::clamp(s, 0, max_scroll);
    }
    return out;
}

// Single-source layout classification derived from form factor and active logical canvas size.
inline LayoutMode compute_layout_mode(ports::FormFactor ff, int logical_w, int logical_h) {
    if (ff == ports::FormFactor::Tv) return LayoutMode::Tv;
    const bool portrait = logical_h > logical_w;
    if (ff == ports::FormFactor::Phone) {
        return portrait ? LayoutMode::PhonePortrait : LayoutMode::PhoneLandscape;
    }
    return portrait ? LayoutMode::TabletPortrait : LayoutMode::TabletLandscape;
}

// Single-source Library/Search grid column count shared across draw, hit-testing, scroll, and D-pad.
inline int library_columns_for_viewport(LayoutMode mode, int usable_w) {
    switch (mode) {
        case LayoutMode::Tv: return 6;
        case LayoutMode::PhonePortrait: return 2;
        case LayoutMode::TabletPortrait: return usable_w >= 1200 ? 4 : 3;
        case LayoutMode::PhoneLandscape: return usable_w >= 1100 ? 4 : 3;
        case LayoutMode::TabletLandscape:
            if (usable_w >= 1640) return 6;
            if (usable_w >= 1320) return 5;
            if (usable_w >= 960) return 4;
            return 3;
    }
    return 6;
}

// Single-source chrome geometry shared by screens_internal.hpp and library_grid_layout().
struct ShellChromeMetrics {
    int margin_x = 80;
    int top_bar_y = 32;
    int top_btn_h = 65;
    int header_bottom = 129;
    int bottom_bar_h = 0;  // non-zero on PhonePortrait (touch bar only; add safe.bottom)
};

inline ShellChromeMetrics compute_shell_chrome_metrics(LayoutMode mode, int logical_w,
                                                       SafeInsets safe = {}) {
    ShellChromeMetrics m;
    switch (mode) {
        case LayoutMode::Tv:
            m.margin_x = 80;
            m.top_bar_y = 32;
            m.top_btn_h = 65;
            m.header_bottom = 129;
            m.bottom_bar_h = 0;
            break;
        case LayoutMode::PhonePortrait:
            m.margin_x = 20;
            m.top_bar_y = 10 + safe.top;
            m.top_btn_h = 56;
            m.header_bottom = m.top_bar_y + m.top_btn_h + 10;
            m.bottom_bar_h = 72;
            break;
        case LayoutMode::PhoneLandscape:
            m.margin_x = 24;
            m.top_bar_y = 8 + safe.top;
            m.top_btn_h = 52;
            m.header_bottom = m.top_bar_y + m.top_btn_h + 8;
            m.bottom_bar_h = 0;
            break;
        case LayoutMode::TabletPortrait:
            m.margin_x = 40;
            m.top_bar_y = 20 + safe.top;
            m.top_btn_h = 72;
            m.header_bottom = m.top_bar_y + m.top_btn_h + 16;
            m.bottom_bar_h = 0;
            break;
        case LayoutMode::TabletLandscape:
            m.margin_x = logical_w >= 1640 ? 80 : 48;
            m.top_bar_y = 24 + safe.top;
            m.top_btn_h = 65;
            m.header_bottom = m.top_bar_y + m.top_btn_h + 20;
            m.bottom_bar_h = 0;
            break;
    }
    return m;
}

// Single-source Home grid and lower-shelf descriptor consumed by draw, nav, views, art, diagnostics.
struct HomeLayoutDescriptor {
    int jump_cols = 6;
    int jump_rows = 1;
    int max_jump_slots = 6;
    int lower_cols = 3;
    int lower_rows_visible = 1;
    int lower_visible_count = 3;
    bool lower_stacked = false;
    bool responsive = false;

    bool has_recent_tile(int titles_n) const { return titles_n >= max_jump_slots; }
    int jump_game_slots(int titles_n) const {
        const int n = std::max(0, titles_n);
        return has_recent_tile(n) ? std::max(0, max_jump_slots - 1) : n;
    }
    int jump_slot_count(int titles_n) const {
        const int n = std::max(0, titles_n);
        return has_recent_tile(n) ? max_jump_slots : n;
    }
    int clamped_lower_count(int lower_n) const {
        const int n = std::max(0, lower_n);
        return responsive ? std::min(n, lower_visible_count) : n;
    }
    int jump_collage_limit(int titles_n) const {
        const int n = std::max(0, titles_n);
        if (!has_recent_tile(n)) return n;
        const int game_slots = jump_game_slots(n);
        return std::min(n, game_slots + 4);
    }
};

inline HomeLayoutDescriptor home_layout_for_mode(LayoutMode mode) {
    switch (mode) {
        case LayoutMode::PhonePortrait:
            return {2, 3, 6, 1, 2, 2, true, true};
        case LayoutMode::PhoneLandscape:
            return {4, 1, 4, 3, 1, 3, false, true};
        case LayoutMode::TabletPortrait:
            return {3, 2, 6, 2, 1, 2, false, true};
        case LayoutMode::Tv:
        case LayoutMode::TabletLandscape:
        default:
            return {6, 1, 6, 3, 1, 3, false, false};
    }
}

// Steps 1-based Jump Back In focus inside the active Home grid.
// Returns 0 when moving Up out of row 0 (caller focuses header), -4 when moving Down past the
// last row (caller focuses lower shelf when available), else the new 1-based focus slot.
inline int home_step_jump_focus(const HomeLayoutDescriptor &d, int titles_n, int focus_1based,
                                int dx, int dy) {
    const int slots = d.jump_slot_count(titles_n);
    if (slots <= 0) return 0;
    const int idx = std::clamp(focus_1based - 1, 0, slots - 1);
    const int cols = std::max(1, d.jump_cols);
    const int row = idx / cols;
    const int col = idx % cols;
    const int rows = (slots + cols - 1) / cols;
    if (dx < 0) {
        return (col > 0 ? idx - 1 : idx) + 1;
    }
    if (dx > 0) {
        const int row_end = std::min(slots - 1, row * cols + cols - 1);
        return (idx < row_end ? idx + 1 : idx) + 1;
    }
    if (dy < 0) {
        if (row <= 0) return 0;
        return (row - 1) * cols + col + 1;
    }
    if (dy > 0) {
        if (row + 1 >= rows) return -4;
        const int next_start = (row + 1) * cols;
        const int next_count = std::min(cols, slots - next_start);
        return next_start + std::min(col, next_count - 1) + 1;
    }
    return idx + 1;
}

// Steps 0-based lower-shelf focus matching stacked (PhonePortrait) or horizontal layouts.
// Returns -1 when moving Up out of row 0 (caller focuses Jump Back In or header).
inline int home_step_lower_focus(const HomeLayoutDescriptor &d, int lower_n, int lower_focus,
                                 int dx, int dy) {
    const int visible = d.clamped_lower_count(lower_n);
    if (visible <= 0) return -1;
    const int idx = std::clamp(lower_focus, 0, visible - 1);
    if (d.lower_stacked) {
        if (dy < 0) return idx > 0 ? idx - 1 : -1;
        if (dy > 0) return idx + 1 < visible ? idx + 1 : idx;
        return idx;
    }
    if (dx < 0) return idx > 0 ? idx - 1 : idx;
    if (dx > 0) return idx + 1 < visible ? idx + 1 : idx;
    if (dy < 0) return -1;
    return idx;
}

inline int consoles_columns_for_mode(LayoutMode mode) {
    switch (mode) {
        case LayoutMode::PhonePortrait: return 1;
        case LayoutMode::TabletPortrait:
        case LayoutMode::PhoneLandscape: return 2;
        case LayoutMode::Tv:
        case LayoutMode::TabletLandscape:
        default: return 6;
    }
}

// Steps responsive Consoles grid (items = consoles_n + 1 including "Connect a console").
// Returns -1 when moving Up from row 0 (caller focuses header).
inline int consoles_step_grid_item(int total_items, int current_item, int cols, int dx, int dy) {
    if (total_items <= 0) return -1;
    const int c = std::max(1, cols);
    const int idx = std::clamp(current_item, 0, total_items - 1);
    const int row = idx / c;
    const int col = idx % c;
    const int rows = (total_items + c - 1) / c;
    if (c == 1) {
        if (dy < 0) return idx > 0 ? idx - 1 : -1;
        if (dy > 0) return idx + 1 < total_items ? idx + 1 : idx;
        return idx;
    }
    if (dx < 0) return col > 0 ? idx - 1 : idx;
    if (dx > 0) {
        const int row_end = std::min(total_items - 1, row * c + c - 1);
        return idx < row_end ? idx + 1 : idx;
    }
    if (dy < 0) {
        if (row <= 0) return -1;
        return (row - 1) * c + col;
    }
    if (dy > 0) {
        if (row + 1 >= rows) return idx;
        const int next_start = (row + 1) * c;
        const int next_count = std::min(c, total_items - next_start);
        return next_start + std::min(col, next_count - 1);
    }
    return idx;
}

// Computes first visible row so `focus_item` stays fully inside `[0, visible_rows)`.
inline int responsive_scroll_row_for_focus(int current_scroll_row, int focus_item, int total_items,
                                           int cols, int visible_rows) {
    if (total_items <= 0) return 0;
    const int c = std::max(1, cols);
    const int vis = std::max(1, visible_rows);
    const int row_count = (total_items + c - 1) / c;
    const int max_scroll = std::max(0, row_count - vis);
    const int focus_row = std::clamp(focus_item, 0, total_items - 1) / c;
    int s = std::clamp(current_scroll_row, 0, max_scroll);
    if (focus_row < s) s = focus_row;
    else if (focus_row >= s + vis) s = focus_row - vis + 1;
    return std::clamp(s, 0, max_scroll);
}

// GameDetail focus step matching stacked portrait buttons (Play over [Favorite | Cast/Back])
// vs horizontal TV/landscape row. Returns -1 when moving Up to header.
// Focus IDs match detail_focus: 0 = Play, 1 = Favorite, 2 = Back, 3 = Cast.
inline int detail_step_focus_for_mode(LayoutMode mode, int current, bool cloud_playable,
                                      int dx, int dy, bool can_cast = false) {
    const bool stacked = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait);
    const bool show_cast = cloud_playable && can_cast && (mode != LayoutMode::Tv);
    if (show_cast) {
        const int cur = (current == 0 || current == 1 || current == 3) ? current : 0;
        if (!stacked) {
            // Horizontal row: [Play (0) | Favorite (1) | Cast (3)].
            if (dy < 0) return -1;
            if (dx < 0) {
                if (cur == 3) return 1;
                return 0;
            }
            if (dx > 0) {
                if (cur == 0) return 1;
                return 3;
            }
            return cur;
        }
        // Stacked: row 0 = Play (0), row 1 = [Favorite (1) | Cast (3)].
        if (dy < 0) return cur == 0 ? -1 : 0;
        if (dy > 0) return cur == 0 ? 1 : cur;
        if (cur == 1 && dx > 0) return 3;
        if (cur == 3 && dx < 0) return 1;
        return cur;
    }
    const int max_focus = cloud_playable ? 1 : 2;
    const int cur = std::clamp(current, 0, max_focus);
    if (!stacked) {
        if (dy < 0) return -1;
        if (dx < 0) return std::max(0, cur - 1);
        if (dx > 0) return std::min(max_focus, cur + 1);
        return cur;
    }
    // Stacked: row 0 = Play (0), row 1 = Favorite (1) or [Favorite (1) | Back (2)].
    if (dy < 0) return cur == 0 ? -1 : 0;
    if (dy > 0) return cur == 0 ? 1 : cur;
    if (!cloud_playable && cur >= 1) {
        if (dx < 0) return 1;
        if (dx > 0) return 2;
    }
    return cur;
}

// Converts physical pixel safe-area insets into logical canvas units using ceil() so content
// never clips under rounded cutouts or notches, clamped per edge to prevent collapsing the UI.
inline SafeInsets physical_to_logical_insets(SafeInsets px, int out_w, int out_h, int logical_w,
                                             int logical_h) {
    if (out_w <= 0 || out_h <= 0 || logical_w <= 0 || logical_h <= 0) return {};
    auto convert = [](int edge_px, int out_dim, int logical_dim) {
        if (edge_px <= 0) return 0;
        const int scaled = static_cast<int>(std::ceil(
            static_cast<double>(edge_px) * static_cast<double>(logical_dim) / static_cast<double>(out_dim)));
        return std::clamp(scaled, 0, logical_dim / 3);
    };
    return {
        convert(px.top, out_h, logical_h),
        convert(px.right, out_w, logical_w),
        convert(px.bottom, out_h, logical_h),
        convert(px.left, out_w, logical_w),
    };
}

// Rescales logical safe-area insets computed for (base_w, base_h) into a UI-scaled logical canvas.
inline SafeInsets rescale_safe_insets(SafeInsets base, int base_w, int base_h, int target_w,
                                      int target_h) {
    if (base_w == target_w && base_h == target_h) return base;
    return physical_to_logical_insets(base, base_w, base_h, target_w, target_h);
}

// Clipped hit-region geometry for vertically scrolled lists so off-screen rows never steal taps.
struct ClippedRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool empty() const { return w <= 0 || h <= 0; }
};

inline ClippedRect clip_hit_rect_vertical(int x, int y, int w, int h, int clip_top, int clip_bottom) {
    if (w <= 0 || h <= 0 || clip_bottom <= clip_top) return {x, y, 0, 0};
    const int y0 = std::max(y, clip_top);
    const int y1 = std::min(y + h, clip_bottom);
    if (y1 <= y0) return {x, y0, 0, 0};
    return {x, y0, w, y1 - y0};
}

// Pure single-source policy for touch-first interaction mode (hides 10-foot TV focus rings on
// portable touchscreens while keeping FormFactor::Tv permanently false).
inline bool initial_touch_input_mode(const ports::PlatformCapabilities &caps) {
    return caps.has_touchscreen && caps.form_factor != ports::FormFactor::Tv;
}

inline bool resolve_touch_input_mode(ports::FormFactor ff, bool requested_touch_mode) {
    return ff != ports::FormFactor::Tv && requested_touch_mode;
}

inline bool should_show_focus_ring(ports::FormFactor ff, bool touch_mode, bool focused) {
    return focused && !resolve_touch_input_mode(ff, touch_mode);
}

// Returns true when an SDL key event should exit touch-first mode and restore 10-foot focus rings.
// Android system Back (SDL_SCANCODE_AC_BACK / SDLK_AC_BACK) keeps touch mode active.
inline bool key_exits_touch_mode(int scancode, int keycode, int ac_back_scancode,
                                 int ac_back_keycode) {
    return scancode != ac_back_scancode && keycode != ac_back_keycode;
}

// Pure continuous vertical touch/wheel scroll math (portable form factors only; TV stays at 0).
inline bool supports_touch_drag_scroll(LayoutMode mode) { return mode != LayoutMode::Tv; }

inline int clamp_scroll_px(int scroll_px, int max_scroll_px, LayoutMode mode = LayoutMode::PhonePortrait) {
    if (mode == LayoutMode::Tv) return 0;
    const int cap = std::max(0, max_scroll_px);
    return std::clamp(scroll_px, 0, cap);
}

// Natural vertical scrolling: dragging finger UP (dy_logical < 0) scrolls content DOWN (+scroll_px);
// dragging finger DOWN (dy_logical > 0) scrolls content UP (-scroll_px). Never mutates TV layouts.
inline int apply_touch_scroll_delta(int current_px, float dy_logical, int max_scroll_px,
                                    LayoutMode mode = LayoutMode::PhonePortrait) {
    if (mode == LayoutMode::Tv) return 0;
    const int cap = std::max(0, max_scroll_px);
    if (cap <= 0) return 0;
    const int base = std::clamp(current_px, 0, cap);
    if (!std::isfinite(dy_logical) || dy_logical == 0.0f) return base;
    const int next = static_cast<int>(std::clamp(static_cast<long>(base) + std::lround(static_cast<double>(-dy_logical)),
                                                 0L, static_cast<long>(cap)));
    return next;
}

// Pure deterministic touch inertia / momentum scrolling physics (portable form factors only).
// Uses exponential friction decay v(t) = v0 * exp(-dt / tau) in logical px/s with the same sign
// convention as dy_logical (negative = finger dragged up = scroll content down).
// Coasting launches strictly on explicit finger-up (start_coast), never on a drag-pause timer.
struct ScrollMomentum {
    static constexpr float kTauSec = 0.30f;
    static constexpr float kMaxVelocity = 4200.0f;
    static constexpr float kMinLaunchVelocity = 140.0f;
    static constexpr float kStopVelocity = 24.0f;
    static constexpr double kIdleResetSec = 0.12;

    float velocity_px_s = 0.0f;
    float residual_px = 0.0f;
    double last_input_s = -1.0;
    double last_step_s = -1.0;
    bool coasting = false;

    void cancel() {
        velocity_px_s = 0.0f;
        residual_px = 0.0f;
        last_input_s = -1.0;
        last_step_s = -1.0;
        coasting = false;
    }

    bool active() const { return coasting && std::fabs(velocity_px_s) >= kStopVelocity; }
    bool needs_tick() const { return active(); }

    // Records a drag sample `dy_logical` at monotonic time `now_s`.
    void note_drag(float dy_logical, double now_s) {
        if (!std::isfinite(dy_logical) || !std::isfinite(now_s) || dy_logical == 0.0f) return;
        coasting = false;
        residual_px = 0.0f;
        if (last_input_s >= 0.0) {
            const double dt = now_s - last_input_s;
            if (dt > 0.001 && dt <= kIdleResetSec) {
                const float inst_v = std::clamp(
                    static_cast<float>(static_cast<double>(dy_logical) / dt),
                    -kMaxVelocity, kMaxVelocity);
                if (velocity_px_s * inst_v < 0.0f) {
                    velocity_px_s = inst_v;
                } else {
                    velocity_px_s = velocity_px_s * 0.45f + inst_v * 0.55f;
                }
            } else if (dt > kIdleResetSec) {
                velocity_px_s = 0.0f;
            }
        }
        last_input_s = now_s;
        last_step_s = now_s;
    }

    // Launches coasting strictly on explicit finger-up (e.g. ShellGestureKind::ScrollEnd).
    bool start_coast(double now_s) {
        if (!std::isfinite(now_s) || last_input_s < 0.0) {
            cancel();
            return false;
        }
        if ((now_s - last_input_s) > kIdleResetSec) {
            cancel();
            return false;
        }
        if (std::fabs(velocity_px_s) < kMinLaunchVelocity) {
            cancel();
            return false;
        }
        velocity_px_s = std::clamp(velocity_px_s, -kMaxVelocity, kMaxVelocity);
        coasting = true;
        last_step_s = now_s;
        return true;
    }

    // Advances inertia by `dt_s` seconds, returning the logical dy delta to apply.
    float step_dt(double dt_s) {
        if (!active() || !std::isfinite(dt_s) || dt_s <= 0.0) return 0.0f;
        const double clamped_dt = std::min(dt_s, 0.05);
        const float decay = static_cast<float>(std::exp(-clamped_dt / static_cast<double>(kTauSec)));
        const float v_prev = velocity_px_s;
        const float v_next = v_prev * decay;
        const float dy = v_prev * kTauSec * (1.0f - decay) + residual_px;
        const float whole = std::trunc(dy);
        residual_px = dy - whole;
        velocity_px_s = v_next;
        if (std::fabs(velocity_px_s) < kStopVelocity) {
            cancel();
        }
        return whole;
    }

    // Frame-loop step: advances only while explicitly coasting (never auto-coasts mid-drag).
    float step(double now_s) {
        if (!active() || !std::isfinite(now_s)) return 0.0f;
        if (last_step_s < 0.0) {
            last_step_s = now_s;
            return 0.0f;
        }
        const double dt = now_s - last_step_s;
        last_step_s = now_s;
        return step_dt(dt);
    }
};

// Minimally adjusts continuous pixel scroll so an item [item_top, item_top + item_h] sits inside
// the visible viewport [scroll_px, scroll_px + viewport_h] when switching back to D-pad navigation.
inline int sync_scroll_px_for_item(int current_scroll_px, int item_top_unscrolled, int item_h,
                                   int viewport_h, int max_scroll_px, int edge_pad = 0,
                                   LayoutMode mode = LayoutMode::PhonePortrait) {
    if (mode == LayoutMode::Tv) return 0;
    const int cap = std::max(0, max_scroll_px);
    if (cap <= 0 || viewport_h <= 0) return 0;
    int s = std::clamp(current_scroll_px, 0, cap);
    const int pad = std::max(0, edge_pad);
    const int top = item_top_unscrolled - pad;
    const int bottom = item_top_unscrolled + std::max(0, item_h) + pad;
    if (top < s) {
        s = top;
    } else if (bottom > s + viewport_h) {
        s = bottom - viewport_h;
    }
    return std::clamp(s, 0, cap);
}

// Single-source slim scrollbar geometry shared by all scrollable portable screens.
struct ScrollbarMetrics {
    bool visible = false;
    int track_y = 0;
    int track_h = 0;
    int thumb_y = 0;
    int thumb_h = 0;
};

inline ScrollbarMetrics compute_scrollbar_metrics(int track_y, int track_h, int viewport_h,
                                                  int content_h, int scroll_px,
                                                  int min_thumb_h = 32) {
    ScrollbarMetrics out;
    if (track_h <= 0 || viewport_h <= 0 || content_h <= viewport_h) return out;
    const int max_scroll = content_h - viewport_h;
    const int clamped = std::clamp(scroll_px, 0, max_scroll);
    out.visible = true;
    out.track_y = track_y;
    out.track_h = track_h;
    const int raw_thumb = static_cast<int>(
        std::lround(static_cast<double>(track_h) * static_cast<double>(viewport_h) /
                    static_cast<double>(content_h)));
    out.thumb_h = std::clamp(raw_thumb, std::min(min_thumb_h, track_h), track_h);
    const int travel = std::max(0, track_h - out.thumb_h);
    out.thumb_y = track_y + static_cast<int>(
        std::lround(static_cast<double>(travel) * static_cast<double>(clamped) /
                    static_cast<double>(max_scroll)));
    return out;
}

// Single-source effective portable scroll_px for responsive Consoles shared across draw,
// backdrop key, rotation clamp, and pointer scroll so drags always start from the displayed offset.
inline int effective_consoles_portable_scroll_px(bool responsive, bool touch_scroll_active,
                                                 int scroll_px, int scroll_row,
                                                 int focus, int saved_focus,
                                                 bool header_focused, int console_count,
                                                 int cols, int visible_rows,
                                                 int pitch, int max_scroll_px,
                                                 int refresh_focus_sentinel = -3) {
    if (!responsive || console_count <= 0 || max_scroll_px <= 0) return 0;
    if (touch_scroll_active || scroll_px > 0) {
        return std::clamp(scroll_px, 0, max_scroll_px);
    }
    const int total_items = console_count + 1;
    const int focus_item = (!header_focused && focus == refresh_focus_sentinel)
                               ? console_count
                               : std::clamp(focus >= 0 ? focus : saved_focus, 0, console_count);
    const int sr = responsive_scroll_row_for_focus(scroll_row, focus_item, total_items, cols,
                                                   visible_rows);
    return std::clamp(sr * std::max(0, pitch), 0, max_scroll_px);
}

// Exact vertical advance of screens::draw_wrapped() for `line_count` lines: each drawn line
// advances by `line_h + line_gap`, matching draw_wrapped()'s return value pixel-for-pixel.
inline int wrapped_block_advance_px(int line_count, int line_h, int line_gap) {
    if (line_count <= 0 || line_h <= 0) return 0;
    return line_count * (line_h + std::max(0, line_gap));
}

// Single-source stepper slider layout preserving exact TV/landscape metrics at w >= 260
// while guaranteeing zero chevron/value overlap at narrow portrait widths (e.g. w = 220).
struct StepperSliderLayout {
    int left_chevron_cx = 0;
    int right_chevron_cx = 0;
    int chevron_size = 18;
    int track_x = 0;
    int track_w = 0;
    int label_x_right = 0;
    int label_max_w = 0;
};

inline StepperSliderLayout compute_stepper_slider_layout(int x, int w, bool editing) {
    StepperSliderLayout out;
    out.label_x_right = x + w;
    const bool narrow = w < 260;
    out.chevron_size = narrow ? 16 : 18;
    const int arrow_pad = editing ? (narrow ? 20 : 24) : 0;
    const int gap = narrow ? 10 : 14;
    const int usable = std::max(0, w - gap - arrow_pad * 2);
    int label_w = narrow ? std::clamp(usable * 54 / 100, 64, 124) : 124;
    int track_w = usable - label_w;
    if (track_w < 56 && usable > 56) {
        track_w = 56;
        label_w = std::max(0, usable - track_w);
    } else if (track_w < 0) {
        track_w = 0;
        label_w = std::max(0, usable);
    }
    out.track_x = x + arrow_pad;
    out.track_w = track_w;
    out.label_max_w = label_w;
    out.left_chevron_cx = x + (narrow ? 9 : 10);
    out.right_chevron_cx = out.track_x + out.track_w + (narrow ? 11 : 14);
    return out;
}

// Maximum number of wrapped text lines that fit strictly within `avail_h` pixels.
inline int max_wrapped_lines_for_height(int avail_h, int line_h, int line_gap) {
    if (avail_h <= 0 || line_h <= 0) return 1;
    const int gap = std::max(0, line_gap);
    return std::max(1, (avail_h + gap) / std::max(1, line_h + gap));
}

// Single-source floating PiP dock width and geometry shared across TV, Tablet, and Phone.
constexpr int compute_pip_width(int screen_w) {
    const int w = screen_w * 420 / 1920;
    const int max_w = screen_w > 160 ? screen_w - 160 : screen_w;
    const int min_w = 320 < max_w ? 320 : max_w;
    return w < min_w ? min_w : (w > max_w ? max_w : w);
}

struct PipDockGeom {
    int px = 0, py = 0, pw = 0, ph = 0;
    int video_x = 0, video_y = 0, video_w = 0, video_h = 0;
};

inline PipDockGeom compute_pip_dock_geom(LayoutMode mode, int screen_w, int screen_h, SafeInsets safe = {}) {
    const ShellChromeMetrics cm = compute_shell_chrome_metrics(mode, screen_w, safe);
    const int content_bottom = screen_h - safe.bottom - cm.bottom_bar_h;
    PipDockGeom d;
    d.pw = compute_pip_width(screen_w);
    const int pad = std::max(10, d.pw * 12 / 440);
    const int vw = d.pw - 2 * pad;
    const int vh = vw * 9 / 16;
    const int strip = 42;
    d.ph = strip + vh + strip;
    const int right_margin = (mode == LayoutMode::Tv) ? 80 : cm.margin_x;
    const int bottom_margin = (mode == LayoutMode::PhonePortrait)
                                  ? 16
                                  : (mode == LayoutMode::PhoneLandscape ? 24 : 78);
    d.px = std::max(safe.left + 8, screen_w - right_margin - safe.right - d.pw);
    d.py = std::max(safe.top + 8, content_bottom - bottom_margin - d.ph);
    d.video_x = d.px + pad;
    d.video_y = d.py + strip;
    d.video_w = vw;
    d.video_h = vh;
    return d;
}

// Resolves SDL mouse event coordinates into UI logical canvas coordinates.
// When SDL_RenderGetLogicalSize() is active (ren_lw > 0 && ren_lh > 0), SDL2's event watch has
// already scaled window coords into logical coords, so we must NOT re-scale by lw / ww.
struct PointerCoords {
    int x = 0;
    int y = 0;
};

inline PointerCoords resolve_pointer_from_window(int wx, int wy, int ren_lw, int ren_lh,
                                                 int ww, int wh, int ui_lw, int ui_lh) {
    const int max_x = std::max(0, ui_lw - 1);
    const int max_y = std::max(0, ui_lh - 1);
    if (ren_lw > 0 && ren_lh > 0) {
        const int lx = (ren_lw == ui_lw) ? wx : (wx * ui_lw / ren_lw);
        const int ly = (ren_lh == ui_lh) ? wy : (wy * ui_lh / ren_lh);
        return {std::clamp(lx, 0, max_x), std::clamp(ly, 0, max_y)};
    }
    const int lx = ww > 0 ? (wx * ui_lw / ww) : wx;
    const int ly = wh > 0 ? (wy * ui_lh / wh) : wy;
    return {std::clamp(lx, 0, max_x), std::clamp(ly, 0, max_y)};
}

// Hardware video plane rectangle expressed in the sink's 100% base video canvas coordinates
// (1920x1080 on TV; compute_logical_viewport(ff, out_w, out_h, 100) on Android Phone/Tablet).
struct VideoDisplayRect {
    int x = 0;
    int y = 0;
    int w = 1920;
    int h = 1080;
};

inline VideoDisplayRect compute_video_fullscreen_rect(ports::FormFactor ff, int out_w, int out_h) {
    const LogicalViewport base = compute_logical_viewport(ff, out_w, out_h, 100);
    return {0, 0, base.width, base.height};
}

// Maps a UI-logical rectangle (e.g. PiP dock in scaled UI coordinates) onto the sink's 100% base
// video canvas so webOS NDL/SS4S, Tizen EMSS (1920x1080), and Android MediaCodec SurfaceView stay
// aligned at every UI scale (85%, 100%, 115%, 130%).
inline VideoDisplayRect map_ui_rect_to_video_canvas(int rx, int ry, int rw, int rh,
                                                    int ui_w, int ui_h,
                                                    int base_w, int base_h) {
    if (base_w <= 0 || base_h <= 0) return {rx, ry, rw, rh};
    if (ui_w <= 0 || ui_h <= 0 || (ui_w == base_w && ui_h == base_h)) {
        return {rx, ry, rw, rh};
    }
    auto scale_axis = [](int v, int src_dim, int dst_dim) {
        return static_cast<int>(std::lround(static_cast<double>(v) * static_cast<double>(dst_dim) /
                                            static_cast<double>(src_dim)));
    };
    const int x0 = std::clamp(scale_axis(rx, ui_w, base_w), 0, base_w);
    const int y0 = std::clamp(scale_axis(ry, ui_h, base_h), 0, base_h);
    const int x1 = std::clamp(scale_axis(rx + rw, ui_w, base_w), x0, base_w);
    const int y1 = std::clamp(scale_axis(ry + rh, ui_h, base_h), y0, base_h);
    return {x0, y0, x1 - x0, y1 - y0};
}

// Selects which native video display rect to resync when the logical viewport or safe insets
// change (e.g. rotating between Portrait PiP and Landscape fullscreen, or changing UI scale).
enum class ViewportVideoResyncMode : uint8_t {
    None,
    PipRect,
    Fullscreen,
};

inline ViewportVideoResyncMode resolve_viewport_video_resync(ports::FormFactor form_factor,
                                                             bool stream_active,
                                                             bool session_overlay,
                                                             bool pip_live, bool pip_paused,
                                                             bool ui_scale_changed = false) {
    if (!stream_active) return ViewportVideoResyncMode::None;
    if (!session_overlay) {
        // TV stays on the 1920x1080 base video plane; skip redundant mid-playback fullscreen
        // area resyncs on spurious SDL resize events unless UI scale itself changed.
        if (form_factor == ports::FormFactor::Tv && !ui_scale_changed) {
            return ViewportVideoResyncMode::None;
        }
        return ViewportVideoResyncMode::Fullscreen;
    }
    if (pip_live && !pip_paused) return ViewportVideoResyncMode::PipRect;
    return ViewportVideoResyncMode::None;
}

// Pure 2D D-pad navigation for the Phone Controller Picker modal.
// Focus slots: [0..paired_n-1] Paired TVs (2-button bar: 0=Use as controller, 1=Forget),
// [paired_n..paired_n+disc_n-1] Nearby TVs, [footer_base+0]=Scan, +1=Manual IP, +2=Close.
struct CastPickerFocus {
    int focus = 0;
    int subfocus = 0;
};

inline CastPickerFocus cast_picker_step_focus(LayoutMode mode, int paired_n, int disc_n,
                                              CastPickerFocus cur, int dx, int dy) {
    paired_n = std::max(0, paired_n);
    disc_n = std::max(0, disc_n);
    const int footer_base = paired_n + disc_n;
    const int max_focus = footer_base + 2;

    cur.focus = std::clamp(cur.focus, 0, max_focus);
    cur.subfocus = (cur.focus < paired_n) ? std::clamp(cur.subfocus, 0, 1) : 0;

    const bool portrait =
        (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait);
    if (portrait) {
        // Portrait layout: stacked list above Row 1 [Scan | Manual IP] above Row 2 [Close].
        if (dx < 0) {
            if (cur.focus < paired_n) {
                cur.subfocus = 0;
            } else if (cur.focus == footer_base + 1) {
                cur.focus = footer_base;
            }
        } else if (dx > 0) {
            if (cur.focus < paired_n) {
                cur.subfocus = 1;
            } else if (cur.focus == footer_base) {
                cur.focus = footer_base + 1;
            }
        } else if (dy < 0) {
            if (cur.focus < paired_n) {
                if (cur.focus > 0) cur.focus--;
            } else if (cur.focus == footer_base + 2) {
                cur.focus = footer_base;
            } else if (cur.focus == footer_base || cur.focus == footer_base + 1) {
                if (footer_base > 0) {
                    const int col = (cur.focus == footer_base + 1) ? 1 : 0;
                    cur.focus = footer_base - 1;
                    if (cur.focus < paired_n) cur.subfocus = col;
                }
            } else if (cur.focus > 0) {
                cur.focus--;
                if (cur.focus < paired_n) cur.subfocus = 0;
            }
        } else if (dy > 0) {
            if (cur.focus < paired_n) {
                if (cur.focus < footer_base - 1) {
                    cur.focus++;
                    if (cur.focus >= paired_n) cur.subfocus = 0;
                } else {
                    cur.focus = footer_base;
                    cur.subfocus = 0;
                }
            } else if (cur.focus < footer_base - 1) {
                cur.focus++;
            } else if (cur.focus == footer_base - 1) {
                cur.focus = footer_base;
            } else if (cur.focus == footer_base || cur.focus == footer_base + 1) {
                cur.focus = footer_base + 2;
            }
        }
        return cur;
    }

    // Landscape layout: 2-column body (Left = Paired TVs, Right = Nearby TVs) above a single
    // horizontal 3-button footer [Scan | Manual IP | Close].
    if (dx < 0) {
        if (cur.focus < paired_n) {
            cur.subfocus = 0;
        } else if (cur.focus < footer_base) {
            if (paired_n > 0) {
                cur.focus = std::min(cur.focus - paired_n, paired_n - 1);
                cur.subfocus = 1;
            }
        } else if (cur.focus > footer_base) {
            cur.focus--;
        }
    } else if (dx > 0) {
        if (cur.focus < paired_n) {
            if (cur.subfocus == 0) {
                cur.subfocus = 1;
            } else if (disc_n > 0) {
                cur.focus = paired_n + std::min(cur.focus, disc_n - 1);
                cur.subfocus = 0;
            }
        } else if (cur.focus >= footer_base && cur.focus < max_focus) {
            cur.focus++;
        }
    } else if (dy < 0) {
        if (cur.focus < paired_n) {
            if (cur.focus > 0) cur.focus--;
        } else if (cur.focus < footer_base) {
            if (cur.focus > paired_n) cur.focus--;
        } else if (cur.focus == footer_base) {
            if (paired_n > 0) {
                cur.focus = paired_n - 1;
                cur.subfocus = 0;
            } else if (disc_n > 0) {
                cur.focus = footer_base - 1;
            }
        } else {
            if (disc_n > 0) {
                cur.focus = footer_base - 1;
            } else if (paired_n > 0) {
                cur.focus = paired_n - 1;
                cur.subfocus = 1;
            }
        }
    } else if (dy > 0) {
        if (cur.focus < paired_n) {
            if (cur.focus + 1 < paired_n) {
                cur.focus++;
            } else {
                cur.focus = footer_base;
                cur.subfocus = 0;
            }
        } else if (cur.focus < footer_base) {
            if (cur.focus + 1 < footer_base) cur.focus++;
            else cur.focus = footer_base + 2;
        }
    }
    return cur;
}

// Single-source geometry for the top-center Phone Controller status bar and [Disconnect] pill.
// Strictly positioned in the open horizontal center band [28%..72%] and below the touch gamepad's
// top-center View/Guide/Menu/Hide bar (y <= 11%) so no shoulder or utility button overlaps it.
struct CompanionControllerBarLayout {
    int bar_x = 0;
    int bar_y = 0;
    int bar_w = 0;
    int bar_h = 0;
    int disconnect_x = 0;
    int disconnect_y = 0;
    int disconnect_w = 0;
    int disconnect_h = 0;

    bool disconnect_contains(int lx, int ly) const {
        return disconnect_w > 0 && disconnect_h > 0 &&
               lx >= disconnect_x && lx < disconnect_x + disconnect_w &&
               ly >= disconnect_y && ly < disconnect_y + disconnect_h;
    }
};

inline CompanionControllerBarLayout compute_companion_controller_bar(int logical_w, int logical_h,
                                                                     SafeInsets safe = {}) {
    CompanionControllerBarLayout out;
    if (logical_w <= 0 || logical_h <= 0) return out;
    const int usable_w = std::max(240, logical_w - safe.left - safe.right);
    const int max_center_w = std::max(240, (logical_w * 44) / 100);
    out.bar_w = std::min({560, max_center_w, usable_w - 24});
    out.bar_h = (logical_h <= 760) ? 58 : 62;
    out.bar_x = (logical_w - out.bar_w) / 2;
    const int min_y = std::max(safe.top + 8, (logical_h * 155) / 1000);
    out.bar_y = std::min(min_y, std::max(safe.top + 8, logical_h - safe.bottom - out.bar_h - 16));

    const int pad = 6;
    out.disconnect_h = out.bar_h - 2 * pad;
    out.disconnect_w = std::clamp((out.bar_w * 34) / 100, 128, 176);
    out.disconnect_x = out.bar_x + out.bar_w - pad - out.disconnect_w;
    out.disconnect_y = out.bar_y + pad;
    return out;
}

// Single-source geometry for the top-center External Display status bar with [Menu] and [End]
// buttons during streaming on a secondary display. Strictly positioned in the open horizontal
// center band [27%..73%] and below the touch gamepad's top-center utility bar (y <= 11.2%) so no
// shoulder or utility button overlaps it.
struct ExternalDisplayBarLayout {
    int bar_x = 0;
    int bar_y = 0;
    int bar_w = 0;
    int bar_h = 0;
    int menu_x = 0;
    int menu_y = 0;
    int menu_w = 0;
    int menu_h = 0;
    int end_x = 0;
    int end_y = 0;
    int end_w = 0;
    int end_h = 0;

    bool menu_contains(int lx, int ly) const {
        return menu_w > 0 && menu_h > 0 &&
               lx >= menu_x && lx < menu_x + menu_w &&
               ly >= menu_y && ly < menu_y + menu_h;
    }

    bool end_contains(int lx, int ly) const {
        return end_w > 0 && end_h > 0 &&
               lx >= end_x && lx < end_x + end_w &&
               ly >= end_y && ly < end_y + end_h;
    }

    bool any_button_contains(int lx, int ly) const {
        return menu_contains(lx, ly) || end_contains(lx, ly);
    }
};

inline ExternalDisplayBarLayout compute_external_display_bar(int logical_w, int logical_h,
                                                             SafeInsets safe = {}) {
    ExternalDisplayBarLayout out;
    if (logical_w <= 0 || logical_h <= 0) return out;
    const int usable_w = std::max(240, logical_w - safe.left - safe.right);
    const int max_center_w = std::max(240, (logical_w * 46) / 100);
    out.bar_w = std::min({580, max_center_w, usable_w - 24});
    out.bar_h = (logical_h <= 760) ? 58 : 62;
    out.bar_x = (logical_w - out.bar_w) / 2;
    const int min_y = std::max(safe.top + 8, (logical_h * 155) / 1000);
    out.bar_y = std::min(min_y, std::max(safe.top + 8, logical_h - safe.bottom - out.bar_h - 16));

    const int pad = 6;
    const int gap = 8;
    const int btn_h = out.bar_h - 2 * pad;
    if (out.bar_w < 340) {
        const int avail = std::max(80, out.bar_w - 2 * pad - gap);
        out.end_w = std::max(40, (avail * 46) / 100);
        out.menu_w = std::max(40, avail - out.end_w);
    } else {
        out.end_w = std::clamp((out.bar_w * 20) / 100, 96, 128);
        out.menu_w = std::clamp((out.bar_w * 22) / 100, 104, 136);
    }
    out.end_h = btn_h;
    out.menu_h = btn_h;
    out.end_x = out.bar_x + out.bar_w - pad - out.end_w;
    out.end_y = out.bar_y + pad;
    out.menu_x = out.end_x - gap - out.menu_w;
    out.menu_y = out.bar_y + pad;
    return out;
}

// Pure 2D D-pad focus stepping for the Google Cast Picker modal.
// Focus slots:
//   [0..device_n-1]: discovered video-capable Cast receivers
//   scan_slot = device_n: [Scan again]
//   ext_slot = device_n + 1 (when has_external_shortcut): [External display / Cast screen]
//   close_slot = device_n + (has_external_shortcut ? 2 : 1): [Close]
inline int google_cast_picker_step_focus(LayoutMode mode, int device_n,
                                         bool has_external_shortcut, int current, int dx, int dy) {
    device_n = std::max(0, device_n);
    const int scan_slot = device_n;
    const int ext_slot = has_external_shortcut ? (device_n + 1) : -1;
    const int close_slot = device_n + (has_external_shortcut ? 2 : 1);
    const int cur = std::clamp(current, 0, close_slot);

    const bool portrait =
        (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait);
    if (portrait) {
        // Portrait visual stack:
        //   Devices 0..device_n-1
        //   Full-width [External display / Cast screen] (ext_slot, if present)
        //   Horizontal row: [Scan again (scan_slot) | Close (close_slot)]
        if (cur < device_n) {
            if (dy < 0) return std::max(0, cur - 1);
            if (dy > 0) {
                if (cur + 1 < device_n) return cur + 1;
                return has_external_shortcut ? ext_slot : scan_slot;
            }
            return cur;
        }
        if (has_external_shortcut && cur == ext_slot) {
            if (dy < 0) return device_n > 0 ? (device_n - 1) : ext_slot;
            if (dy > 0) return scan_slot;
            return cur;
        }
        if (cur == scan_slot) {
            if (dx > 0) return close_slot;
            if (dy < 0) {
                if (has_external_shortcut) return ext_slot;
                return device_n > 0 ? (device_n - 1) : scan_slot;
            }
            return cur;
        }
        if (cur == close_slot) {
            if (dx < 0) return scan_slot;
            if (dy < 0) {
                if (has_external_shortcut) return ext_slot;
                return device_n > 0 ? (device_n - 1) : close_slot;
            }
            return cur;
        }
        return cur;
    }

    // Landscape visual layout:
    //   Devices 0..device_n-1 (vertical list)
    //   Horizontal footer row: [Scan again (scan_slot) | External display (ext_slot) | Close (close_slot)]
    if (cur < device_n) {
        if (dy < 0) return std::max(0, cur - 1);
        if (dy > 0) {
            if (cur + 1 < device_n) return cur + 1;
            return scan_slot;
        }
        return cur;
    }
    if (dy < 0 && device_n > 0) return device_n - 1;
    if (dx < 0) {
        if (cur == close_slot) return has_external_shortcut ? ext_slot : scan_slot;
        if (has_external_shortcut && cur == ext_slot) return scan_slot;
        return cur;
    }
    if (dx > 0) {
        if (cur == scan_slot) return has_external_shortcut ? ext_slot : close_slot;
        if (has_external_shortcut && cur == ext_slot) return close_slot;
        return cur;
    }
    return cur;
}

// Single-source geometry for the top-center Google Cast Controller status bar and [Stop] pill.
// Positioned strictly inside the open horizontal center band [27%..73%] and below the touch
// gamepad's top-center utility bar (y <= 11.2%) so no shoulder or utility button overlaps it.
struct GoogleCastControllerBarLayout {
    int bar_x = 0;
    int bar_y = 0;
    int bar_w = 0;
    int bar_h = 0;
    int route_x = 0;
    int route_y = 0;
    int route_w = 0;
    int route_h = 0;
    int stop_x = 0;
    int stop_y = 0;
    int stop_w = 0;
    int stop_h = 0;

    bool stop_contains(int lx, int ly) const {
        return stop_w > 0 && stop_h > 0 &&
               lx >= stop_x && lx < stop_x + stop_w &&
               ly >= stop_y && ly < stop_y + stop_h;
    }
};

inline GoogleCastControllerBarLayout compute_google_cast_controller_bar(int logical_w,
                                                                        int logical_h,
                                                                        SafeInsets safe = {}) {
    GoogleCastControllerBarLayout out;
    if (logical_w <= 0 || logical_h <= 0) return out;
    const int usable_w = std::max(240, logical_w - safe.left - safe.right);
    const int max_center_w = std::max(240, (logical_w * 46) / 100);
    out.bar_w = std::min({600, max_center_w, usable_w - 24});
    out.bar_h = (logical_h <= 760) ? 58 : 62;
    out.bar_x = (logical_w - out.bar_w) / 2;
    const int min_y = std::max(safe.top + 8, (logical_h * 155) / 1000);
    out.bar_y = std::min(min_y, std::max(safe.top + 8, logical_h - safe.bottom - out.bar_h - 16));

    const int pad = 6;
    const int gap = 8;
    out.stop_h = out.bar_h - 2 * pad;
    out.stop_w = std::clamp((out.bar_w * 20) / 100, 92, 128);
    out.stop_x = out.bar_x + out.bar_w - pad - out.stop_w;
    out.stop_y = out.bar_y + pad;

    out.route_h = out.bar_h - 2 * (pad + 4);
    out.route_w = std::clamp((out.bar_w * 14) / 100, 60, 78);
    out.route_x = out.stop_x - gap - out.route_w;
    out.route_y = out.bar_y + (out.bar_h - out.route_h) / 2;
    return out;
}

}  // namespace xs::ui
