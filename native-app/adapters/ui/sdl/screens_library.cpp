// 1:1 Xbox TV (XDS) OLED Library screen: top pill tabs (y=140, h=63, r=9999) + inline Search pill,
// glass filter pills (y=259, h=63, r=9999), chronological section heading (y=355), and exact
// 6-column 280x280 square grid (x=80..1840, y=400, gap=16, r=16) with 3px #FFFFFF focus ring.
#include "adapters/ui/sdl/design_system.hpp"
#include "adapters/ui/sdl/screens_internal.hpp"
#include "core/application/art_lookahead.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

int library_visible_rows(int screen_h, bool keyboard_open) {
    const int footer_bottom = screen_h - kLibraryFooterSafe;
    const int keyboard_bottom = screen_h - kHintBottom - kHintKeyH - kLibraryKeyboardGap - kLibraryKeyboardH - 16;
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
    ds::sheet_panel(ui, x, y, w, h, kRadiusCard, kOverlay, 160, kOverlayBorder);
    const int pad = kKeyboardPad, gap = kKeyboardGap;
    const int kh = std::max(40, (h - 2 * pad - (static_cast<int>(rows.size()) - 1) * gap) /
                                    static_cast<int>(rows.size()));
    const int inner_w = w - 2 * pad;
    double limit = 1e9;
    for (const auto &row : rows) {
        double units = 0;
        for (const auto &key : row) units += mult(key) / 100.0;
        const int gaps = (static_cast<int>(row.size()) - 1) * gap;
        limit = std::min(limit, (inner_w - gaps) / units);
    }
    const int unit = std::max(34, static_cast<int>(std::floor(limit)));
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
            const bool search_key = key == "SEARCH";
            if (search_key) {
                ui.rounded(kx, ky, kw, kh, kRadiusIcon, focused ? kAccentCtaHover : kAccentCta);
                if (focused) ds::focus_ring(ui, kx, ky, kw, kh, kRadiusIcon, 1.0f, kFocusRing);
            } else {
                ds::glass_surface(ui, kx, ky, kw, kh, kRadiusIcon, focused, hov,
                                  focused ? kGlassButtonFocus : (hov ? kGlassButtonHover : kCard));
            }
            const std::string shown = pretty_key(key);
            if (word) {
                fit_text(ui, shown, kx + kw / 2, vcenter(ui, ky, kh, kTypeMeta, focused ? Weight::Bold : Weight::Regular),
                         kTypeMeta, 14, kw - 12, kText, focused ? Weight::Bold : Weight::Regular, Align::Center);
            } else {
                ui.text(shown, kx + kw / 2, vcenter(ui, ky, kh, kTypeTitle, focused ? Weight::Bold : Weight::Regular),
                        kTypeTitle, kText, focused ? Weight::Bold : Weight::Regular, Align::Center);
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
    const int M = kMargin;
    const int right = W - M;
    const int cw = right - M;
    stage_bg(ui);

    const int n = static_cast<int>(l.titles.size());

    // Top pill tabs at y=140, h=63, radius=9999, 26px Bold, pad=15px 31px.
    const int tab_y = kLibraryTabsY, tab_h = kLibraryTabsH;
    const int tab_pad_x = 31, tab_gap = 12;
    const int tab_facets[3] = {0, 1, 5};  // Recently played, All games, Owned (BYOG)
    int tx = M;
    for (int i : tab_facets) {
        const bool sel = library_filter_selected(l, i);
        const bool focused = !sh.header_focused && l.focus == kLibraryFocusFilters && l.filter_cursor == i;
        const char *label = library_filter_name(i);
        const int lw = ui.measure(label, kTypeTitle, Weight::Bold);
        const int w = lw + 2 * tab_pad_x;
        const bool hov = ui.hover(hit::kFilterBase + i, tx, tab_y, w, tab_h);
        if (sel) {
            ui.rounded(tx, tab_y, w, tab_h, kRadiusPill, kText);
        } else {
            ds::glass_surface(ui, tx, tab_y, w, tab_h, kRadiusPill, false, hov);
        }
        if (focused) {
            if (sel) {
                ui.rounded_outline(tx - 2, tab_y - 2, w + 4, tab_h + 4, kRadiusPill, 2, kStage);
                ds::focus_ring(ui, tx - 2, tab_y - 2, w + 4, tab_h + 4, kRadiusPill, 1.0f, kFocusRing);
            } else {
                ds::focus_ring(ui, tx, tab_y, w, tab_h, kRadiusPill, 1.0f, kFocusRing);
            }
        }
        ui.text(label, tx + w / 2, vcenter(ui, tab_y, tab_h, kTypeTitle, Weight::Bold), kTypeTitle,
                sel ? Color{0, 0, 0} : kText, Weight::Bold, Align::Center);
        tx += w + tab_gap;
    }

    // Inline Search pill right-aligned on the top tabs row (y=140, h=63, radius=9999).
    const int sw = std::min(kLibrarySearchW, std::max(300, right - tx - 24));
    const int sx = right - sw;
    const int sy = tab_y, shh = tab_h;
    const bool search_active = !sh.header_focused && (l.focus == kLibraryFocusSearch || l.keyboard_open);
    const bool hov_search = ui.hover(hit::kSearchField, sx, sy, sw, shh);
    ds::glass_surface(ui, sx, sy, sw, shh, kRadiusPill, search_active, hov_search,
                      search_active ? kGlassButtonFocus : (hov_search ? kGlassButtonHover : kGlassButton));
    ui.icon(Icon::Search, sx + 30, sy + shh / 2, 24, search_active ? kText : muted_color(ui));
    const int qx = sx + 62;
    const int clear_s = 36, clear_x = sx + sw - 14 - clear_s, clear_y = sy + (shh - clear_s) / 2;
    const int qmax = std::max(80, clear_x - 10 - qx);
    if (l.query.empty()) {
        ui.text(T("Search games"), qx, vcenter(ui, sy, shh, kTypeBody, Weight::Regular), kTypeBody,
                search_active ? kTextSoft : muted_color(ui), Weight::Regular);
        if (search_active) ui.fill(qx, sy + 18, 2, shh - 36, kText);
    } else {
        const int qw = fit_text(ui, l.query, qx, vcenter(ui, sy, shh, kTypeBody, Weight::Regular), kTypeBody,
                                18, qmax, kText, Weight::Regular);
        if (search_active) ui.fill(std::min(qx + qw + 5, sx + sw - 64), sy + 18, 2, shh - 36, kText);
    }
    if (!l.query.empty()) {
        const bool hov_clear = ui.hover(hit::kSearchClear, clear_x, clear_y, clear_s, clear_s);
        ui.rounded(clear_x, clear_y, clear_s, clear_s, clear_s / 2,
                   hov_clear ? kGlassButtonHover : Color{255, 255, 255, 24});
        ui.icon(Icon::Close, clear_x + clear_s / 2, clear_y + clear_s / 2, 16, kText);
    }

    // Filter pills at y=259, h=63, radius=9999, rgba(64,69,77,0.55) + 1px border, 26px Regular.
    const int fy = kLibraryFilterY, fh = kLibraryFilterH, fgap = 12, fpad = 24;
    const int filter_facets[3] = {2, 3, 4};  // Game Pass, Cloud gaming, Free to play
    int fx = M;
    for (int i : filter_facets) {
        char count[16] = {};
        if (l.facet_counts[i] > 0) snprintf(count, sizeof count, "%d", l.facet_counts[i]);
        const bool sel = library_filter_selected(l, i);
        const bool focused = !sh.header_focused && l.focus == kLibraryFocusFilters && l.filter_cursor == i;
        const char *label = library_filter_name(i);
        const int label_w = ui.measure(label, kTypeBody, sel ? Weight::Bold : Weight::Regular);
        const int count_w = count[0] ? (10 + ui.measure(count, kTypeMeta, Weight::Regular)) : 0;
        const int w = fpad + label_w + count_w + fpad;
        const bool hov = ui.hover(hit::kFilterBase + i, fx, fy, w, fh);
        if (sel) {
            ui.rounded(fx, fy, w, fh, kRadiusPill, kText);
        } else {
            ds::glass_surface(ui, fx, fy, w, fh, kRadiusPill, false, hov);
        }
        if (focused) {
            if (sel) {
                ui.rounded_outline(fx - 2, fy - 2, w + 4, fh + 4, kRadiusPill, 2, kStage);
                ds::focus_ring(ui, fx - 2, fy - 2, w + 4, fh + 4, kRadiusPill, 1.0f, kFocusRing);
            } else {
                ds::focus_ring(ui, fx, fy, w, fh, kRadiusPill, 1.0f, kFocusRing);
            }
        }
        const Color tc = sel ? Color{0, 0, 0} : kText;
        ui.text(label, fx + fpad, vcenter(ui, fy, fh, kTypeBody, sel ? Weight::Bold : Weight::Regular),
                kTypeBody, tc, sel ? Weight::Bold : Weight::Regular);
        if (count[0]) {
            ui.text(count, fx + w - fpad, vcenter(ui, fy, fh, kTypeMeta, Weight::Regular), kTypeMeta,
                    sel ? Color{0, 0, 0, 170} : muted_color(ui), Weight::Regular, Align::Right);
        }
        fx += w + fgap;
    }

    // Chronological section heading at x=80, y=355, 26px Bold rgba(255,255,255,0.65).
    {
        std::string heading;
        if ((l.filters & catalog_filter::kRecent) != 0 && !l.titles.empty() && l.now_epoch > 0) {
            const char *bucket = recency_bucket_label(l.titles.front().last_played_epoch, l.now_epoch);
            heading = (bucket && *bucket) ? std::string(bucket) : std::string(T("Recently played"));
        } else {
            char buf[64];
            snprintf(buf, sizeof buf, "%d %s", n, T("Games"));
            heading = buf;
        }
        ui.text_raw(heading, M, kLibrarySectionY, kTypeTitle, muted_color(ui), Weight::Bold);
    }

    const int focus_idx = (l.focus >= 1 && l.focus <= n) ? l.focus - 1 : -1;
    const int saved = std::clamp(std::max(1, l.saved_focus) - 1, 0, std::max(0, n - 1));
    const int visible_rows = library_visible_rows(H, l.keyboard_open);
    if (n == 0) {
        const bool searching = !l.query.empty();
        empty_panel(ui, searching ? Icon::Search : Icon::Cloud, searching ? "No matches" : "No games here",
                    searching ? "Try another search or filter." : "Try another filter.", M, kLibraryGridY, cw,
                    320);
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
            home_jump_card_meta(ui, tile, x, y, kLibraryCardW, kLibraryCardH, false, hov, kStage,
                                show_recency ? l.now_epoch : 0, motion, t);
            if (show_recency) {
                const char *bucket = recency_bucket_label(tile.last_played_epoch, l.now_epoch);
                if (bucket && *bucket) {
                    const int bh = 24;
                    const int bw = ui.measure_raw(bucket, kTypeBadge, Weight::Bold) + 18;
                    ds::pill_badge(ui, bucket, x + kLibraryCardW - 12 - bw, y + 12, bh,
                                   alpha(kOverlay, 224), kTextSoft, kTypeBadge, 9, Weight::Bold);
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
            home_jump_card_meta(ui, tile, x, y, kLibraryCardW, kLibraryCardH, true, false, kStage,
                                show_recency ? l.now_epoch : 0, motion, t);
            if (show_recency) {
                const char *bucket = recency_bucket_label(tile.last_played_epoch, l.now_epoch);
                if (bucket && *bucket) {
                    const int bh = 24;
                    const int bw = ui.measure_raw(bucket, kTypeBadge, Weight::Bold) + 18;
                    ds::pill_badge(ui, bucket, x + kLibraryCardW - 12 - bw, y + 12, bh,
                                   alpha(kOverlay, 232), kBrandLime, kTypeBadge, 9, Weight::Bold);
                }
            }
        }
    }

    draw_header(ui, sh, 3);

    if (l.keyboard_open) {
        const int kh = kLibraryKeyboardH;
        const int ky = H - kHintBottom - kHintKeyH - kLibraryKeyboardGap - kh;
        const int fade_top = ky - 64;
        ui.gradient(0, fade_top, W, H - fade_top, alpha(kStage, 0), alpha(kStage, 238), false);
        if (l.query.empty() && !l.titles.empty()) {
            const int bar_h = 40;
            const int bar_y = ky - bar_h - 10;
            ui.rounded(M, bar_y, cw, bar_h, kRadiusPill, alpha(kOverlay, 236));
            ui.rounded_outline(M, bar_y, cw, bar_h, kRadiusPill, 1, kOverlayBorder);
            int dx = M + 18;
            const int label_w = ui.text(T("Popular & recently played"), dx,
                                        vcenter(ui, bar_y, bar_h, kTypeBadge, Weight::Bold), kTypeBadge,
                                        kBrandLime, Weight::Bold);
            dx += label_w + 16;
            for (size_t i = 0; i < l.titles.size() && i < 4; i++) {
                const std::string &name = l.titles[i].name;
                if (name.empty()) continue;
                const int pw = std::min(220, ui.measure_raw(name, kTypeBadge, Weight::Regular) + 22);
                if (dx + pw > M + cw - 14) break;
                ui.rounded(dx, bar_y + 6, pw, bar_h - 12, kRadiusPill, kSurfaceRaised);
                fit_text_raw(ui, name, dx + pw / 2,
                             vcenter(ui, bar_y + 6, bar_h - 12, kTypeBadge, Weight::Regular),
                             kTypeBadge, 11, pw - 14, kTextSoft, Weight::Regular, Align::Center);
                dx += pw + 8;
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

std::vector<std::vector<std::string>> keyboard_rows() {
    return {{"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P"},
            {"A", "S", "D", "F", "G", "H", "J", "K", "L"},
            {"Z", "X", "C", "V", "B", "N", "M", "DEL"},
            {"SPACE", "CLEAR", "SEARCH"}};
}

}  // namespace xs::screens