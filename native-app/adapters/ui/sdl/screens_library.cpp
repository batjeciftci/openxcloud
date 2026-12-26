// screens_library
#include "adapters/ui/sdl/screens_internal.hpp"
#include "adapters/ui/sdl/design_system.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include "core/application/art_lookahead.hpp"

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// Library: Home-style grid with inline search, on-screen keyboard overlay and multi-select facets
// ---------------------------------------------------------------------------------------------
int library_visible_rows(int screen_h, bool keyboard_open) {
    const int footer_bottom = screen_h - kLibraryFooterSafe;
    const int keyboard_bottom = screen_h - kHintBottom - kHintKeyH - kLibraryKeyboardGap - kLibraryKeyboardH -
                                scaled(16);
    const int bottom = keyboard_open ? std::min(footer_bottom, keyboard_bottom) : footer_bottom;
    const int usable = bottom - kLibraryGridY + kLibraryGapY;
    return std::max(1, usable / kLibraryRowPitch);
}

const char *library_filter_name(int f) {
    static const char *const names[] = {"Recently played", "All games", "Game Pass", "Cloud gaming",
                                        "Free to play", "Owned (BYOG)"};
    return T(names[std::clamp(f, 0, 5)]);
}

CatalogFilterMask library_filter_bit(int facet) {
    switch (facet) {
        case 0: return catalog_filter::kRecent;
        case 2: return catalog_filter::kGamePass;
        case 3: return catalog_filter::kCloudPlayable;
        case 4: return catalog_filter::kFreeToPlay;
        case 5: return catalog_filter::kOwned;
        default: return catalog_filter::kAll;
    }
}

bool library_filter_selected(const LibraryState &l, int facet) {
    if (facet == 1) return l.filters == catalog_filter::kAll;
    return (l.filters & library_filter_bit(facet)) != 0;
}

void draw_keyboard_panel(Ui &ui, int key_focus, int x, int y, int w, int h) {
    static const auto rows = keyboard_rows();
    auto mult = [](const std::string &key) {
        if (key == "SPACE") return 300;
        if (key == "CLEAR" || key == "SEARCH") return 190;
        if (key == "DEL") return 150;
        return 100;
    };
    auto pretty_key = [](const std::string &key) {
        if (key == "SPACE") return std::string(T("Space"));
        if (key == "CLEAR") return std::string(T("Clear"));
        if (key == "SEARCH") return std::string(T("Search"));
        if (key == "DEL") return std::string(T("Del"));
        return key;
    };
    ds::sheet_panel(ui, x, y, w, h, kRadiusSheet, kSurface, 160);
    const int pad = kKeyboardPad, gap = kKeyboardGap;
    const int kh = std::max(scaled(40), (h - 2 * pad - (static_cast<int>(rows.size()) - 1) * gap) /
                                             static_cast<int>(rows.size()));
    const int inner_w = w - 2 * pad;
    double limit = 1e9;
    for (const auto &row : rows) {
        double units = 0;
        for (const auto &key : row) units += mult(key) / 100.0;
        const int gaps = (static_cast<int>(row.size()) - 1) * gap;
        limit = std::min(limit, (inner_w - gaps) / units);
    }
    const int unit = std::max(scaled(34), static_cast<int>(std::floor(limit)));
    const int rows_h = static_cast<int>(rows.size()) * kh + (static_cast<int>(rows.size()) - 1) * gap;
    int flat = 0;
    int ky = y + (h - rows_h) / 2;
    for (const auto &row : rows) {
        int row_w = 0;
        for (const auto &key : row) row_w += unit * mult(key) / 100;
        row_w += (static_cast<int>(row.size()) - 1) * gap;
        int kx = x + (w - row_w) / 2;
        for (const auto &key : row) {
            const int kw = unit * mult(key) / 100;
            const bool focused = key_focus == flat;
            const bool hov = ui.hover(hit::kKeyboardBase + flat, kx, ky, kw, kh);
            const bool word = key.size() > 1;
            if (focused) ui.rounded(kx, ky, kw, kh, kRadiusMd, kText);
            else if (hov) ui.rounded(kx, ky, kw, kh, kRadiusMd, kButtonHover);
            else ui.rounded(kx, ky, kw, kh, kRadiusMd, kSurfaceRaised);
            const std::string shown = pretty_key(key);
            const Color tc = focused ? Color{17, 18, 19} : kText;
            if (word) {
                fit_text(ui, shown, kx + kw / 2, vcenter(ui, ky, kh, scaled(20), Weight::Regular), scaled(20),
                         scaled(14), kw - scaled(12), tc, focused ? Weight::Bold : Weight::Regular,
                         Align::Center);
            } else {
                ui.text(shown, kx + kw / 2, vcenter(ui, ky, kh, scaled(27), Weight::Regular), scaled(27), tc,
                        focused ? Weight::Bold : Weight::Regular, Align::Center);
            }
            kx += kw + gap;
            flat++;
        }
        ky += kh + gap;
    }
}

void library_contents(Ui &ui, const LibraryState &l, const Shell &sh, bool draw_hints,
                      MotionState *motion, double t) {
    const int W = ui.width(), H = ui.height();
    const int M = kHomeMargin;
    const int right = W - M;
    const int cw = right - M;
    stage_bg(ui);
    draw_header(ui, sh, 3);

    ui.text(T("Library"), M, kPageTitleY, kTypeTitle, kText, Weight::Bold);
    const int n = static_cast<int>(l.titles.size());
    {
        char meta[64];
        snprintf(meta, sizeof meta, "%d %s", n, T("Games"));
        ui.text(meta, right,
                vcenter(ui, kPageTitleY, ui.line_height(kTypeTitle, Weight::Bold), kTypeSmall, Weight::Regular),
                kTypeSmall, muted_color(ui), Weight::Regular, Align::Right);
    }

    // Inline search field (query retained across screen changes; keyboard opens as an overlay).
    const int sy = kLibrarySearchY, shh = kLibrarySearchH;
    const int sw = std::min(cw, kLibrarySearchW);
    const bool search_active = !sh.header_focused && (l.focus == kLibraryFocusSearch || l.keyboard_open);
    const bool hov_search = ui.hover(hit::kSearchField, M, sy, sw, shh);
    ui.rounded(M, sy, sw, shh, kRadiusPill, search_active ? kText : (hov_search ? kPill : kSurfaceRaised));
    const Color sicon = search_active ? Color{17, 18, 19} : muted_color(ui);
    ui.icon(Icon::Search, M + scaled(30), sy + shh / 2, scaled(23), sicon);
    const int qx = M + scaled(62);
    const int clear_s = scaled(34), clear_x = M + sw - scaled(14) - clear_s, clear_y = sy + (shh - clear_s) / 2;
    const int qmax = std::max(scaled(80), clear_x - scaled(12) - qx);
    const int cursor_y = sy + scaled(17), cursor_h = shh - 2 * scaled(17);
    const Color qc = search_active ? Color{17, 18, 19} : (l.query.empty() ? muted_color(ui) : kText);
    if (l.query.empty()) {
        ui.text(T("Search games"), qx, vcenter(ui, sy, shh, scaled(24), Weight::Regular), scaled(24),
                search_active ? Color{17, 18, 19, 145} : muted_color(ui), Weight::Regular);
        if (search_active) ui.fill(qx, cursor_y, 2, cursor_h, qc);
    } else {
        const int qw = fit_text(ui, l.query, qx, vcenter(ui, sy, shh, kTypeSearch, Weight::Regular), kTypeSearch,
                                scaled(18), qmax, qc, Weight::Regular);
        if (search_active)
            ui.fill(std::min(qx + qw + scaled(5), M + sw - scaled(64)), cursor_y, 2, cursor_h, qc);
    }
    if (!l.query.empty()) {
        const bool hov_clear = ui.hover(hit::kSearchClear, clear_x, clear_y, clear_s, clear_s);
        const Color cbg = search_active ? Color{17, 18, 19, 30} : (hov_clear ? kButtonHover : kPill);
        ui.rounded(clear_x, clear_y, clear_s, clear_s, clear_s / 2, cbg);
        ui.icon(Icon::Close, clear_x + clear_s / 2, clear_y + clear_s / 2, scaled(14),
                search_active ? Color{17, 18, 19} : (hov_clear ? kText : kTextSoft));
    }

    // Multi-select facet chips: selected fills are white; focus uses lift/glow, never a border/line.
    const int fy = kLibraryFilterY, fh = kLibraryFilterH, fgap = scaled(8), fs = kTypeSmall, fpad = scaled(16);
    const int count_gap = scaled(8), count_fs = scaled(15), grow = scaled(3);
    int fx = M;
    for (int i = 0; i < 6; i++) {
        char count[16] = {};
        if (l.facet_counts[i] > 0) snprintf(count, sizeof count, "%d", l.facet_counts[i]);
        const bool sel = library_filter_selected(l, i);
        const bool focused = !sh.header_focused && l.focus == kLibraryFocusFilters && l.filter_cursor == i;
        const char *label = library_filter_name(i);
        const int label_w = ui.measure(label, fs, sel ? Weight::Bold : Weight::Regular);
        const int count_w = count[0] ? count_gap + ui.measure(count, count_fs, Weight::Regular) : 0;
        const int w = std::max(scaled(76), fpad + label_w + count_w + fpad);
        const bool hov = ui.hover(hit::kFilterBase + i, fx, fy, w, fh);
        if (focused)
            ui.glow(fx + w / 2, fy + fh / 2 + scaled(4), w * 72 / 100, fh * 160 / 100, Color{0, 0, 0, 150});
        const Color bg = sel ? kText : (focused ? kPill : (hov ? kPillHover : kSurfaceRaised));
        const int gx = focused ? fx - grow : fx, gy = focused ? fy - grow : fy;
        const int gw = focused ? w + 2 * grow : w, gh = focused ? fh + 2 * grow : fh;
        ui.rounded(gx, gy, gw, gh, kRadiusPill, bg);
        const Color tc = sel ? Color{17, 18, 19} : (focused || hov ? kText : kTextSoft);
        ui.text(label, fx + fpad, vcenter(ui, fy, fh, fs, sel ? Weight::Bold : Weight::Regular), fs, tc,
                sel ? Weight::Bold : Weight::Regular);
        if (count[0]) {
            ui.text(count, fx + w - fpad, vcenter(ui, fy, fh, count_fs, Weight::Regular), count_fs,
                    sel ? Color{17, 18, 19, 160} : (focused ? kTextSoft : muted_color(ui)), Weight::Regular,
                    Align::Right);
        }
        fx += w + fgap;
    }

    const int focus_idx = (l.focus >= 1 && l.focus <= n) ? l.focus - 1 : -1;
    const int saved = std::clamp(std::max(1, l.saved_focus) - 1, 0, std::max(0, n - 1));
    const int visible_rows = library_visible_rows(H, l.keyboard_open);
    if (n == 0) {
        const bool searching = !l.query.empty();
        empty_panel(ui, searching ? Icon::Search : Icon::Cloud, searching ? "No matches" : "No games here",
                    searching ? "Try another search or filter." : "Try another filter.", M, kLibraryGridY, cw,
                    scaled(320));
    } else {
        const int scroll_row =
            l.keyboard_open
                ? 0
                : application::grid_scroll_row_for_focus(l.scroll_row, focus_idx >= 0 ? focus_idx : saved, n,
                                                         kLibraryColumns, visible_rows);
        const int start = scroll_row * kLibraryColumns;
        const int end = std::min(n, start + visible_rows * kLibraryColumns);
        const bool cards_interactive = !l.keyboard_open;
        int focus_local = -1;
        const bool show_recency = (l.filters & catalog_filter::kRecent) != 0 && l.now_epoch > 0;
        for (int i = start; i < end; i++) {
            const int row = i / kLibraryColumns;
            const int col = i % kLibraryColumns;
            const int x = M + col * (kLibraryCardW + kLibraryGapX);
            const int y = kLibraryGridY + (row - scroll_row) * kLibraryRowPitch;
            const bool focused = focus_idx == i && cards_interactive;
            if (focused) {
                focus_local = i;
                continue;
            }
            const bool hov = cards_interactive && ui.hover(hit::kTitleBase + i, x, y, kLibraryCardW, kLibraryCardH);
            const auto &tile = l.titles[static_cast<size_t>(i)];
            home_jump_card(ui, tile, x, y, kLibraryCardW, kLibraryCardH, false, hov, kBase, motion, t);
            if (show_recency) {
                const char *bucket = recency_bucket_label(tile.last_played_epoch, l.now_epoch);
                if (bucket && *bucket) {
                    const int bh = scaled(22);
                    const int bw = ui.measure_raw(bucket, kTypeBadge, Weight::Bold) + scaled(18);
                    ds::pill_badge(ui, bucket, x + kLibraryCardW - scaled(10) - bw, y + scaled(10), bh,
                                   alpha(kOverlay, 224), kTextSoft, kTypeBadge, scaled(9), Weight::Bold);
                }
            }
        }
        if (focus_local >= 0) {
            const int row = focus_local / kLibraryColumns;
            const int col = focus_local % kLibraryColumns;
            const int x = M + col * (kLibraryCardW + kLibraryGapX);
            const int y = kLibraryGridY + (row - scroll_row) * kLibraryRowPitch;
            ui.hover(hit::kTitleBase + focus_local, x, y, kLibraryCardW, kLibraryCardH);
            const auto &tile = l.titles[static_cast<size_t>(focus_local)];
            home_jump_card(ui, tile, x, y, kLibraryCardW, kLibraryCardH, true, false, kBase, motion, t);
            if (show_recency) {
                const char *bucket = recency_bucket_label(tile.last_played_epoch, l.now_epoch);
                if (bucket && *bucket) {
                    const int bh = scaled(22);
                    const int bw = ui.measure_raw(bucket, kTypeBadge, Weight::Bold) + scaled(18);
                    ds::pill_badge(ui, bucket, x + kLibraryCardW - scaled(10) - bw, y + scaled(10), bh,
                                   alpha(kOverlay, 232), kAccent, kTypeBadge, scaled(9), Weight::Bold);
                }
            }
        }
    }

    if (l.keyboard_open) {
        const int kh = kLibraryKeyboardH;
        const int ky = H - kHintBottom - kHintKeyH - kLibraryKeyboardGap - kh;
        const int fade_top = ky - scaled(64);
        ui.gradient(0, fade_top, W, H - fade_top, alpha(kStage, 0), alpha(kStage, 238), false);
        if (l.query.empty() && !l.titles.empty()) {
            const int bar_h = scaled(40);
            const int bar_y = ky - bar_h - scaled(10);
            ui.rounded(M - 1, bar_y - 1, cw + 2, bar_h + 2, kRadiusPill, border_color(ui));
            ui.rounded(M, bar_y, cw, bar_h, kRadiusPill, alpha(kOverlay, 236));
            int dx = M + scaled(18);
            const int label_w = ui.text(T("Popular & recently played"), dx,
                                        vcenter(ui, bar_y, bar_h, kTypeCaption, Weight::Bold), kTypeCaption,
                                        kAccent, Weight::Bold);
            dx += label_w + scaled(16);
            for (size_t i = 0; i < l.titles.size() && i < 4; i++) {
                const std::string &name = l.titles[i].name;
                if (name.empty()) continue;
                const int pw = std::min(scaled(220), ui.measure_raw(name, kTypeCaption, Weight::Regular) + scaled(22));
                if (dx + pw > M + cw - scaled(14)) break;
                ui.rounded(dx, bar_y + scaled(6), pw, bar_h - scaled(12), kRadiusPill, kSurfaceRaised);
                fit_text_raw(ui, name, dx + pw / 2,
                             vcenter(ui, bar_y + scaled(6), bar_h - scaled(12), kTypeCaption, Weight::Regular),
                             kTypeCaption, scaled(11), pw - scaled(14), kTextSoft, Weight::Regular,
                             Align::Center);
                dx += pw + scaled(8);
            }
        }
        draw_keyboard_panel(ui, l.key_focus, M, ky, cw, kh);
    }

    if (draw_hints) {
        Hint hints[7];
        int hn = 0;
        const char *ok = sh.hint_pad ? "A" : "OK";
        const char *back = sh.hint_pad ? "B" : "BACK";
        const char *tab_key = sh.hint_pad ? "LB / RB" : "CH+ / CH-";
        if (sh.header_focused) {
            hints[hn++] = {ok, "Select"};
            hints[hn++] = {"LEFT / RIGHT", "Switch"};
            hints[hn++] = {"DOWN", "Search"};
            hints[hn++] = {back, "Back"};
        } else if (l.keyboard_open) {
            hints[hn++] = {ok, "Type"};
            hints[hn++] = {"LEFT / RIGHT", "Move"};
            hints[hn++] = {"UP / DOWN", "Move"};
            hints[hn++] = {back, "Close"};
        } else if (l.focus == kLibraryFocusSearch) {
            hints[hn++] = {ok, "Type"};
            hints[hn++] = {"DOWN", "Filters"};
            hints[hn++] = {tab_key, "Tabs"};
            hints[hn++] = {back, l.query.empty() ? "Back" : "Clear"};
        } else if (l.focus == kLibraryFocusFilters) {
            hints[hn++] = {ok, "Confirm"};
            hints[hn++] = {"LEFT / RIGHT", "Filter"};
            hints[hn++] = {"DOWN", "Games"};
            hints[hn++] = {tab_key, "Tabs"};
            hints[hn++] = {back, "Back"};
        } else {
            hints[hn++] = {ok, "Details"};
            hints[hn++] = {sh.hint_pad ? "X" : "PLAY", "Quick play"};
            hints[hn++] = {"UP / DOWN", "Scroll"};
            hints[hn++] = {"LEFT / RIGHT", "Browse"};
            hints[hn++] = {sh.hint_pad ? "LB / RB" : "PAGE UP / PAGE DOWN", "Page"};
            hints[hn++] = {back, "Back"};
        }
        footer_hints(ui, hints, hn);
    }
}

uint64_t library_backdrop_key(Ui &ui, const LibraryState &l, const Shell &sh) {
    uint64_t k = backdrop_base_key(ui);
    hash_shell_header(k, sh);
    const int n = static_cast<int>(l.titles.size());
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.focus)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.saved_focus)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.scroll_row)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.filter_cursor)));
    hash_mix(k, l.keyboard_open ? 1u : 0u);
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.key_focus)));
    hash_mix(k, static_cast<uint64_t>(l.filters));
    hash_mix(k, static_cast<uint64_t>(l.now_epoch / 60));
    hash_mix(k, static_cast<uint64_t>(n));
    for (int i = 0; i < 6; i++)
        hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.facet_counts[i])));
    hash_text(k, l.query);
    const int cols = kLibraryColumns;
    const int visible_rows = library_visible_rows(ui.height(), l.keyboard_open);
    const int focus_idx = (l.focus >= 1 && l.focus <= n) ? l.focus - 1 : -1;
    const int saved = std::clamp(std::max(1, l.saved_focus) - 1, 0, std::max(0, n - 1));
    const int scroll_row =
        l.keyboard_open
            ? 0
            : application::grid_scroll_row_for_focus(l.scroll_row, focus_idx >= 0 ? focus_idx : saved, n, cols,
                                                     visible_rows);
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(scroll_row)));
    const int start = scroll_row * cols;
    const int end = std::min(n, start + visible_rows * cols);
    for (int i = start; i < end; i++) hash_title_tile(k, l.titles[static_cast<size_t>(i)]);
    return k;
}

void library(Ui &ui, const LibraryState &l, const Shell &sh, bool pip, MotionState *motion, double t) {
    (void)pip;
    const bool modal = sh.overlay != Overlay::None || sh.confirm != kConfirmNone;
    if (!modal) {
        ui.release_cached_layer();
        library_contents(ui, l, sh, !sh.suppress_hints, motion, t);
        return;
    }
    ui.set_hover_enabled(false);
    const uint64_t key = library_backdrop_key(ui, l, sh);
    bool drawn = ui.draw_cached_layer(key);
    if (!drawn) {
        if (ui.begin_cached_layer(key)) {
            library_contents(ui, l, sh, false, nullptr, 0.0);
            ui.end_cached_layer();
            drawn = ui.draw_cached_layer(key);
        }
        if (!drawn) library_contents(ui, l, sh, false, nullptr, 0.0);
    }
    ui.set_hover_enabled(true);
    const float op = (motion && sh.confirm == kConfirmNone) ? motion->overlay_progress(t) : 1.0f;
    draw_shell_overlay(ui, sh, t, op);
}

// ---------------------------------------------------------------------------------------------
// Search + on-screen keyboard
// ---------------------------------------------------------------------------------------------
std::vector<std::vector<std::string>> keyboard_rows() {
    return {{"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P"},
            {"A", "S", "D", "F", "G", "H", "J", "K", "L"},
            {"Z", "X", "C", "V", "B", "N", "M", "DEL"},
            {"SPACE", "CLEAR", "SEARCH"}};
}

}  // namespace xs::screens
