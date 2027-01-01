// 1:1 Xbox TV (XDS) Library & Search screens:
// - Library: L2 pill tabs ("Recently played" | "My games"), glass filter pills ("Last played on" /
//   "Filter by"), chronological Today/Yesterday 6-column 280x280 groups, shimmer skeleton.
// - Search: Centered [480,129,960,65] capsule, "Most popular on cloud" with exact 280x420 2:3
//   portrait poster cards, floating TV OSK [440,214,1040,320] r=32 with live filtered results,
//   and shimmer loading skeleton.
#include "design_system.hpp"
#include "screens_internal.hpp"
#include "application/art_lookahead.hpp"
#include "application/spatial_navigation.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

int library_visible_rows(int screen_h, bool keyboard_open) {
    if (keyboard_open) return 1;
    const int bottom = screen_h - kLibraryFooterSafe;
    const int usable = bottom - kLibraryGridY + kLibraryGapY;
    return std::max(1, usable / kLibraryRowPitch);
}

application::LibraryGridLayout library_grid_layout(const LibraryState &l, int screen_h,
                                                   int64_t now_epoch_override,
                                                   int screen_w,
                                                   SafeInsets safe,
                                                   LayoutMode mode) {
    const int64_t now_epoch = now_epoch_override > 0 ? now_epoch_override : l.now_epoch;
    std::vector<int64_t> epochs;
    epochs.reserve(l.titles.size());
    for (const auto &tile : l.titles) epochs.push_back(tile.last_played_epoch);

    const int eff_w = screen_w > 0 ? screen_w : 1920;
    const bool is_tv = (mode == LayoutMode::Tv);
    const ShellChromeMetrics cm = compute_shell_chrome_metrics(mode, eff_w, safe);
    const int margin_x = cm.margin_x;
    const int header_bottom = cm.header_bottom;
    const int bottom_bar_h = cm.bottom_bar_h;
    const int m_l = margin_x + safe.left;
    const int m_r = margin_x + safe.right;
    const int avail_w = std::max(320, eff_w - m_l - m_r);
    const int cols = library_columns_for_viewport(mode, avail_w);
    const int gap_x = (mode == LayoutMode::TabletPortrait) ? 20 : kLibraryGapX;
    const int gap_y = gap_x;
    constexpr int kBaseGridW = kLibraryColumns * kLibraryCardW + (kLibraryColumns - 1) * kLibraryGapX;
    const int grid_w = (is_tv || mode == LayoutMode::TabletLandscape) ? std::min(avail_w, kBaseGridW) : avail_w;
    const int origin_x = ((is_tv || mode == LayoutMode::TabletLandscape) && avail_w > kBaseGridW)
                             ? (m_l + (avail_w - kBaseGridW) / 2)
                             : m_l;
    const int card_w = (is_tv && grid_w >= kBaseGridW)
                           ? kLibraryCardW
                           : std::max(120, (grid_w - (cols - 1) * gap_x) / cols);
    const int card_h = (mode == LayoutMode::PhoneLandscape) ? std::min(card_w, 240) : card_w;

    application::LibraryGridMetrics m;
    m.origin_x = origin_x;
    m.columns = cols;
    m.gap_x = gap_x;
    m.gap_y = gap_y;
    if (l.search_mode) {
        const int poster_w = (is_tv && grid_w >= kBaseGridW) ? kSearchPosterW : card_w;
        int poster_h = (is_tv && grid_w >= kBaseGridW) ? kSearchPosterH
                                                       : (mode == LayoutMode::PhoneLandscape
                                                              ? std::min(poster_w * 3 / 2, 260)
                                                              : (poster_w * 3 / 2));
        m.grouped = false;
        if (is_tv) {
            const TvSearchOskLayout osk = compute_tv_search_osk_layout(screen_h);
            m.section_y = l.keyboard_open ? osk.section_y : kSearchHeadingY;
            m.header_h = l.keyboard_open ? osk.header_h : (kSearchGridY - kSearchHeadingY);
            if (l.keyboard_open && osk.compact_h) {
                const int avail_preview_h = std::max(140, screen_h - safe.bottom - 20 - (m.section_y + m.header_h));
                poster_h = std::min(poster_h, avail_preview_h);
            }
            m.viewport_bottom = application::tv_search_viewport_bottom(
                screen_h, safe.bottom, kLibraryFooterSafe, l.keyboard_open, osk.section_y,
                osk.header_h, poster_h);
        } else {
            const int search_y = header_bottom + (mode == LayoutMode::PhoneLandscape ? 8 : 14);
            const int search_h = (mode == LayoutMode::PhonePortrait) ? 76 : (mode == LayoutMode::PhoneLandscape ? 56 : 65);
            const int osk_h = (mode == LayoutMode::PhoneLandscape) ? 256 : 300;
            m.section_y = l.keyboard_open ? (search_y + search_h + 14 + osk_h + 14) : (search_y + search_h + 24);
            m.header_h = 44;
            m.viewport_top = m.section_y + m.header_h;
            m.viewport_bottom = screen_h - safe.bottom - bottom_bar_h - 16;
            m.render_bottom = screen_h - safe.bottom - bottom_bar_h;
        }
        m.card_w = poster_w;
        m.card_h = poster_h;
        m.group_gap_y = 0;
    } else {
        const bool is_recent = (l.filters & catalog_filter::kRecent) != 0;
        m.grouped = is_recent && l.sort == LibrarySort::Default && now_epoch > 0;
        if (is_tv) {
            m.section_y = kLibrarySectionY;
            m.header_h = kLibraryGridY - kLibrarySectionY;  // 48
            m.viewport_bottom = screen_h - kLibraryFooterSafe - safe.bottom;
        } else if (mode == LayoutMode::PhonePortrait) {
            // Top bar -> L2 tabs (46) -> 3-row wrapped filters (38+6+38+6+38 = 126) -> section header (42)
            m.section_y = header_bottom + 6 + 46 + 8 + 126 + 12;
            m.header_h = 42;
            m.viewport_top = m.section_y;
            m.viewport_bottom = screen_h - safe.bottom - bottom_bar_h - 12;
            m.render_bottom = screen_h - safe.bottom - bottom_bar_h;
        } else if (mode == LayoutMode::PhoneLandscape) {
            // Compact bar -> tabs (40) -> 2 filter rows (36+6+36 = 78) -> section header (38)
            m.section_y = header_bottom + 6 + 40 + 6 + 78 + 10;
            m.header_h = 38;
            m.viewport_top = m.section_y;
            m.viewport_bottom = screen_h - safe.bottom - 12;
            m.render_bottom = screen_h - safe.bottom;
        } else if (mode == LayoutMode::TabletPortrait) {
            // Header -> tabs (56) -> 2 filter rows (48+8+48 = 104) -> section header (48)
            m.section_y = header_bottom + 10 + 56 + 10 + 104 + 16;
            m.header_h = 48;
            m.viewport_top = m.section_y;
            m.viewport_bottom = screen_h - safe.bottom - 20;
            m.render_bottom = screen_h - safe.bottom;
        } else {
            m.section_y = std::max(kLibrarySectionY, header_bottom + 10 + 54 + 10 + 104 + 16);
            m.header_h = kLibraryGridY - kLibrarySectionY;
            m.viewport_top = m.section_y;
            m.viewport_bottom = screen_h - kLibraryFooterSafe - safe.bottom;
            m.render_bottom = screen_h - safe.bottom;
        }
        m.card_w = card_w;
        m.card_h = card_h;
        m.group_gap_y = 20;
    }
    return application::build_library_grid_layout(epochs, now_epoch, m);
}

namespace {

const char *recency_bucket_heading(application::RecencyBucket b) {
    switch (b) {
        case application::RecencyBucket::Today: return T("Today");
        case application::RecencyBucket::Yesterday: return T("Yesterday");
        case application::RecencyBucket::PastWeek: return T("Past week");
        case application::RecencyBucket::PastMonth: return T("Past month");
        case application::RecencyBucket::Older: return T("Older");
        default: return T("Recently played");
    }
}

const char *library_filter_name(int f) {
    static const char *const names[] = {"Recently played", "My games",    "Game Pass",
                                        "Cloud gaming",    "Free to play", "Owned",
                                        "Favorites",       "Sort",         "Touch",
                                        "Mouse & keyboard", "All genres"};
    return T(names[std::clamp(f, 0, 10)]);
}

int library_active_facet_count(CatalogFilterMask filters, const std::string &selected_genre) {
    static constexpr int kFacets[6] = {2, 3, 4, 6, 8, 9};
    int count = 0;
    for (int facet : kFacets)
        if (catalog_filter_selected(filters, facet)) ++count;
    if (!selected_genre.empty()) ++count;
    return count;
}

// Exact xbox-tv-ui-port 280x420 (2:3) portrait poster card for Search discovery & results.
void draw_search_poster_tile(Ui &ui, const TitleTile &t, int x, int y, int w, int h,
                             bool focused, bool hovered, Color base_bg,
                             MotionState *motion, double time_s) {
    const LayoutMode mode = ui.layout_mode();
    const bool is_phone = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::PhoneLandscape);
    const bool show_foc = ds::show_focus_ring(ui, focused);
    const bool fluid = motion && motion->allows_displacement(time_s);
    const float fp = show_foc ? (motion ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kRadiusTile, fp, kFocusRing, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    ui.rounded(cx, cy, cw, ch, r, kCard);
    art_rounded(ui, t.art, cx, cy, cw, ch, r, base_bg, Icon::Cloud, motion, time_s);

    // Subtle resting bottom scrim for monochrome badge readability
    ui.vertical_scrim(cx, cy, cw, ch, is_phone ? 0.52f : 0.65f, is_phone ? 0.85f : 0.88f, 1.0f, 0,
                      is_phone ? 150 : 155, is_phone ? 220 : 185);

    const bool has_badge = t.badges.game_pass || t.badges.ea_play || t.badges.ubisoft_plus ||
                           t.badges.owned || !t.badges.cloud_playable;
    const int title_fs = is_phone ? 20 : kTypeTitle;
    const int pub_fs = is_phone ? 15 : kTypeMeta;
    const int pad = is_phone ? 14 : 16;

    // Focused poster reveals title + publisher; on mobile, always show crisp title at rest.
    if (show_foc && fp > 0.02f) {
        ui.vertical_scrim(cx, cy, cw, ch, 0.42f, 0.78f, 1.0f, 0,
                          static_cast<uint8_t>(std::lround(165.0f * fp)),
                          static_cast<uint8_t>(std::lround(235.0f * fp)));
        const int slide_y = fluid ? static_cast<int>(std::lround((1.0f - fp) * 6.0f)) : 0;
        const std::string name = t.name.empty() ? std::string(T("Cloud game")) : t.name;
        const int text_w = cw - 2 * pad;
        auto lines = wrap_lines(ui, name, title_fs, text_w, Weight::Bold);
        const int shown_lines = std::min<int>(2, lines ? static_cast<int>(lines->size()) : 1);
        const int title_lh = ui.line_height(title_fs, Weight::Bold);
        const bool has_pub = !t.publisher.empty();
        const int pub_y = cy + ch - 40 + slide_y;
        const int title_y = (has_pub ? (pub_y - 4) : (cy + ch - pad + slide_y)) - shown_lines * title_lh;
        draw_wrapped(ui, name, cx + pad, title_y, title_fs, text_w, 2,
                     alpha(kText, static_cast<int>(std::lround(255.0f * fp))), Weight::Bold, Align::Left, 2);
        if (has_pub) {
            fit_text_raw(ui, t.publisher, cx + pad, pub_y, pub_fs, 13, text_w,
                         alpha(muted_color(ui), static_cast<int>(std::lround(166.0f * fp))),
                         Weight::Regular);
        }
    } else if (!t.art || is_phone) {
        const std::string name = t.name.empty() ? std::string(T("Cloud game")) : t.name;
        const int text_w = cw - 2 * pad;
        auto lines = wrap_lines(ui, name, title_fs, text_w, Weight::Bold);
        const int shown_lines = std::min<int>(2, lines ? static_cast<int>(lines->size()) : 1);
        const int title_lh = ui.line_height(title_fs, Weight::Bold);
        const int bottom_y = cy + ch - pad;
        draw_wrapped(ui, name, cx + pad, bottom_y - shown_lines * title_lh,
                     title_fs, text_w, 2, kText, Weight::Bold, Align::Left, 2);
    }

    // Top-left status badge stays clear of the bottom focused title bar and top-right favorite star.
    if (has_badge) {
        const auto br = application::tile_status_badge_rect(cx, cy, cw, cw, 26, t.favorite);
        draw_tile_badge(ui, t.badges, br.x, br.y, br.h, true, br.w);
    }
    if (t.favorite) draw_favorite_badge(ui, cx, cy, cw);
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (is_phone) ui.rounded_outline(cx, cy, cw, ch, r, 1, Color{255, 255, 255, 24});
    if (show_foc) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

// Floating TV / compact On-Screen Keyboard (clamped to W - safe and H - safe).
void draw_osk_panel(Ui &ui, int key_focus, int py_override = 214) {
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const int pad_outer = (mode == LayoutMode::PhonePortrait) ? 16 : kMargin;
    const int avail_w = std::max(320, W - safe.left - safe.right - 2 * pad_outer);
    const int pw = std::min(1040, avail_w);
    const bool tv_compact = (mode == LayoutMode::Tv && H < 900);
    const TvSearchOskLayout tv_osk = compute_tv_search_osk_layout(H);
    const bool compact_h = (mode == LayoutMode::PhoneLandscape || H < 900);
    const int pad_x = (pw < 760) ? 12 : 24;
    const int pad_y = tv_compact ? tv_osk.pad_y : (compact_h ? 14 : 20);
    const int key_gap = tv_compact ? tv_osk.key_gap : ((pw < 760) ? 6 : 10);
    const int key_h = tv_compact ? tv_osk.key_h : (compact_h ? 50 : 62);
    const int ph = pad_y * 2 + 4 * key_h + 3 * key_gap;
    const int px = safe.left + (W - safe.left - safe.right - pw) / 2;
    const int py = std::clamp(py_override, safe.top + 8, std::max(safe.top + 8, content_bottom_y(ui) - ph - 8));
    ds::sheet_panel(ui, px, py, pw, ph, kRadiusSheet, kElevation2Translucent, 180, kHairline);

    const auto rows = keyboard_rows();
    const int row_w = pw - pad_x * 2;
    int flat = 0;
    int focus_x = 0, focus_y = 0, focus_w = 0, focus_h = 0;
    bool have_focus = false;

    for (int r = 0; r < static_cast<int>(rows.size()); r++) {
        const int y = py + pad_y + r * (key_h + key_gap);
        const int cols = static_cast<int>(rows[static_cast<size_t>(r)].size());
        if (r < 3) {
            const float kw = static_cast<float>(row_w - key_gap * (cols - 1)) / static_cast<float>(cols);
            for (int c = 0; c < cols; c++) {
                const std::string &key = rows[static_cast<size_t>(r)][static_cast<size_t>(c)];
                const int kx = px + pad_x + static_cast<int>(std::lround(static_cast<float>(c) * (kw + key_gap)));
                const int ikw = static_cast<int>(std::lround(kw));
                const bool focused = ds::show_focus_ring(ui, flat == key_focus);
                const bool hov = ui.hover(hit::kKeyboardBase + flat, kx, y, ikw, key_h);
                const bool is_bksp = (key == "BKSP" || key == "DEL");
                const Color bg = focused ? kGlassButtonHover : (hov ? kGlassButtonHover : (is_bksp ? kGlassButton : kSurfaceRaised));
                ui.rounded(kx, y, ikw, key_h, kRadiusIcon, bg);
                if (is_bksp) {
                    ui.icon(Icon::Backspace, kx + ikw / 2, y + key_h / 2, 30, kText);
                } else {
                    ui.text_raw(key, kx + ikw / 2, vcenter(ui, y, key_h, 24, Weight::Bold), 24, kText,
                                Weight::Bold, Align::Center);
                }
                if (focused) {
                    focus_x = kx; focus_y = y; focus_w = ikw; focus_h = key_h;
                    have_focus = true;
                }
                flat++;
            }
        } else {
            const float base_kw = static_cast<float>(row_w - key_gap * 9) / 11.2f;
            float cur_x = static_cast<float>(px + pad_x);
            for (int c = 0; c < cols; c++) {
                const std::string &key = rows[static_cast<size_t>(r)][static_cast<size_t>(c)];
                float kw = base_kw;
                if (key == "SPACE") kw = base_kw * 1.6f;
                else if (key == "CLEAR" || key == "DONE" || key == "SEARCH") kw = base_kw * 1.3f;
                const int kx = static_cast<int>(std::lround(cur_x));
                const int ikw = static_cast<int>(std::lround(kw));
                const bool focused = ds::show_focus_ring(ui, flat == key_focus);
                const bool hov = ui.hover(hit::kKeyboardBase + flat, kx, y, ikw, key_h);
                const bool is_done = (key == "DONE" || key == "SEARCH");
                const bool is_special = (key.size() > 1);
                Color bg = kSurfaceRaised;
                if (is_done) bg = (focused || hov) ? kAccentCtaHover : kAccentCta;
                else if (focused || hov) bg = kGlassButtonHover;
                else if (is_special) bg = kGlassButton;
                ui.rounded(kx, y, ikw, key_h, kRadiusIcon, bg);
                const std::string label = (key == "SPACE") ? std::string(T("Space"))
                                          : ((key == "CLEAR") ? std::string(T("Clear"))
                                                              : (is_done ? std::string(T("Done")) : key));
                const int fs = is_special ? kTypeMeta : 24;
                fit_text_raw(ui, label, kx + ikw / 2, vcenter(ui, y, key_h, fs, Weight::Bold), fs, 14,
                             ikw - 10, kText, Weight::Bold, Align::Center);
                if (focused) {
                    focus_x = kx; focus_y = y; focus_w = ikw; focus_h = key_h;
                    have_focus = true;
                }
                cur_x += kw + static_cast<float>(key_gap);
                flat++;
            }
        }
    }

    if (have_focus) {
        ds::focus_ring(ui, focus_x, focus_y, focus_w, focus_h, kRadiusIcon, 1.0f, kFocusRing);
    }
}

}  // namespace

void library_contents(Ui &ui, const LibraryState &l, const Shell &sh, bool draw_hints,
                      MotionState *motion, double t) {
    (void)draw_hints;
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const bool is_tv = (mode == LayoutMode::Tv);
    const bool is_phone_port = (mode == LayoutMode::PhonePortrait);
    const bool is_phone_land = (mode == LayoutMode::PhoneLandscape);
    const ShellChromeMetrics cm = shell_chrome_metrics(ui);
    const application::LibraryGridLayout grid_layout = library_grid_layout(l, H, -1, W, safe, mode);
    const int M = grid_layout.metrics.origin_x;
    const int cols = grid_layout.metrics.columns;
    const int gap_x = grid_layout.metrics.gap_x;
    const int card_w = grid_layout.metrics.card_w;
    const int card_h = grid_layout.metrics.card_h;
    const int cw = cols * card_w + (cols - 1) * gap_x;
    const int right = M + cw;
    const int avail_w = std::max(320, W - cm.margin_x * 2 - safe.left - safe.right);
    const int poster_w = card_w;
    const int poster_h = card_h;
    stage_bg(ui);

    // Subtle atmospheric top radial wash
    ui.radial_wash(-32, 0, W + 64, std::min(H, 920),
                   l.search_mode ? 0.50f : 0.48f, 0.0f, 0.44f, 0.56f,
                   l.search_mode ? Color{60, 74, 86, 120} : Color{64, 78, 72, 125});

    const int n = static_cast<int>(l.titles.size());
    const float shimmer = motion::shimmer_phase(t, motion ? motion->tier : MotionTier::Fluid);

    // ---- SEARCH SCREEN (/en-us/search) -------------------------------------------------------
    if (l.search_mode) {
        const int sw = is_tv ? std::min(kLibrarySearchW, avail_w) : std::min(is_phone_port ? avail_w : 960, avail_w);
        const int sx = is_phone_port ? (safe.left + cm.margin_x)
                                     : (safe.left + (W - safe.left - safe.right - sw) / 2);
        const int sy = is_tv ? kLibrarySearchY : (cm.header_bottom + (is_phone_land ? 8 : 14));
        const int shh = is_phone_port ? 76 : (is_phone_land ? 56 : kLibrarySearchH);
        const bool search_focused = !sh.header_focused && l.focus == kLibraryFocusSearch && !l.keyboard_open;
        const bool editing = l.keyboard_open;

        if (l.loading) {
            ui.shimmer_rect(M, grid_layout.metrics.section_y, std::min(340, cw), 30, 8, shimmer, kStage);
            const int row0_y = grid_layout.metrics.section_y + grid_layout.metrics.header_h;
            for (int i = 0; i < cols; i++) {
                const int px = M + i * (poster_w + gap_x);
                ui.rounded(px, row0_y, poster_w, poster_h, kRadiusTile, kCard);
                ui.shimmer_rect(px, row0_y, poster_w, poster_h, kRadiusTile,
                                shimmer - static_cast<float>(i) * 0.05f, kStage);
            }
        } else {
            const int head_y = grid_layout.metrics.section_y;
            const int grid_y = grid_layout.metrics.section_y + grid_layout.metrics.header_h;
            std::string primary_heading;
            if (l.query.empty()) {
                primary_heading = T("Most popular on cloud");
            } else {
                primary_heading = std::string(T("Results for \"")) + l.query + "\" (" +
                                  std::to_string(n) + ")";
            }
            fit_text_raw(ui, primary_heading, M, head_y, kTypeSection, 20, cw, kText, Weight::Bold);

            if (n == 0) {
                draw_wrapped(ui, T("No matching games found. Try a different title or press Back to clear."),
                             M, head_y + 56, kTypeTitle, cw, 6, muted_color(ui), Weight::Regular,
                             Align::Left, 3);
            } else {
                const int focus_idx = (l.focus >= 1 && l.focus <= n && !editing) ? (l.focus - 1) : -1;
                const int saved = std::clamp(std::max(1, l.saved_focus) - 1, 0, std::max(0, n - 1));
                const int row_pitch = poster_h + grid_layout.metrics.gap_y;
                if (!is_tv) {
                    const int max_scroll = editing ? 0 : grid_layout.max_scroll_px();
                    const int eff_scroll_px = grid_layout.effective_portable_scroll_px(
                        editing, l.touch_scroll_active, l.scroll_px, l.scroll_row, l.focus, l.saved_focus);
                    const int clip_top = grid_y;
                    const int clip_bottom = content_bottom_y(ui);
                    const int draw_clip_top = (eff_scroll_px > 0) ? clip_top : (clip_top - 12);
                    int focus_draw = -1;
                    application::LibraryGridCell focus_cell{};
                    {
                        ScopedClipRect clip(ui, 0, draw_clip_top, W,
                                            std::max(0, clip_bottom - draw_clip_top));
                        const int max_rows = editing ? std::min(1, grid_layout.row_count())
                                                     : grid_layout.row_count();
                        for (int r = 0; r < max_rows; ++r) {
                            const auto &row = grid_layout.rows[static_cast<size_t>(r)];
                            const int py = grid_layout.row_y_px(r, eff_scroll_px);
                            if (py + poster_h <= draw_clip_top) continue;
                            if (py >= clip_bottom) break;
                            for (int c = 0; c < row.count; ++c) {
                                const int idx = row.start_index + c;
                                const auto cell = grid_layout.cell_for_index_px(idx, eff_scroll_px);
                                if (idx == focus_idx) {
                                    focus_draw = idx;
                                    focus_cell = cell;
                                    continue;
                                }
                                const bool hov =
                                    !editing && hover_clipped(ui, hit::kTitleBase + idx, cell.x, cell.y,
                                                              cell.w, cell.h, clip_top, clip_bottom);
                                draw_search_poster_tile(ui, l.titles[static_cast<size_t>(idx)], cell.x,
                                                        cell.y, cell.w, cell.h, false, hov, kStage, motion, t);
                            }
                        }
                        if (focus_draw >= 0) {
                            hover_clipped(ui, hit::kTitleBase + focus_draw, focus_cell.x, focus_cell.y,
                                          focus_cell.w, focus_cell.h, clip_top, clip_bottom);
                            draw_search_poster_tile(ui, l.titles[static_cast<size_t>(focus_draw)],
                                                    focus_cell.x, focus_cell.y, focus_cell.w, focus_cell.h,
                                                    true, false, kStage, motion, t);
                        }
                    }
                    if (!editing && max_scroll > 0) {
                        const int content_h = std::max(0, grid_layout.content_bottom_unscrolled() - grid_y);
                        const int viewport_h = std::max(1, grid_layout.metrics.viewport_bottom - grid_y);
                        const int sb_x = std::min(W - safe.right - 8, right + 8);
                        draw_slim_scrollbar(ui, sb_x, grid_y, std::max(40, clip_bottom - grid_y - 8),
                                            viewport_h, content_h, eff_scroll_px);
                    }
                } else {
                    const int scroll_row =
                        editing ? 0 : grid_layout.scroll_row_for_focus(l.scroll_row, focus_idx >= 0 ? focus_idx : saved);
                    const int vis_rows = editing ? 1 : grid_layout.visible_row_span(scroll_row);
                    const int start = scroll_row * cols;
                    const int end = std::min(n, start + vis_rows * cols);
                    int focus_draw = -1;

                    const bool show_secondary_heading = is_tv && !editing && l.query.empty() && scroll_row == 0 && n > cols;
                    for (int i = start; i < end; i++) {
                        const int row = (i / cols) - scroll_row;
                        const int col = i % cols;
                        const int px = M + col * (poster_w + gap_x);
                        const int py = grid_y + row * (show_secondary_heading ? (row_pitch + 108) : row_pitch);
                        if (py >= content_bottom_y(ui)) break;
                        if (row == 1 && col == 0 && show_secondary_heading) {
                            ui.text(T("Recently added"), M, py - 68, kTypeSection, kText, Weight::Bold);
                        }
                        if (i == focus_idx) {
                            focus_draw = i;
                            continue;
                        }
                        const bool hov = !editing && ui.hover(hit::kTitleBase + i, px, py, poster_w, poster_h);
                        draw_search_poster_tile(ui, l.titles[static_cast<size_t>(i)], px, py,
                                                poster_w, poster_h, false, hov, kStage, motion, t);
                    }
                    if (focus_draw >= 0) {
                        const int row = (focus_draw / cols) - scroll_row;
                        const int col = focus_draw % cols;
                        const int px = M + col * (poster_w + gap_x);
                        const int py = grid_y + row * (show_secondary_heading ? (row_pitch + 108) : row_pitch);
                        ui.hover(hit::kTitleBase + focus_draw, px, py, poster_w, poster_h);
                        draw_search_poster_tile(ui, l.titles[static_cast<size_t>(focus_draw)], px, py,
                                                poster_w, poster_h, true, false, kStage, motion, t);
                    }
                }
            }
        }

        // TV / compact On-Screen Keyboard floating directly under Search capsule
        if (editing) {
            draw_osk_panel(ui, l.key_focus, is_tv ? compute_tv_search_osk_layout(H).osk_y : (sy + shh + 14));
        }

        draw_header(ui, sh, 4);

        // Search capsule
        const bool hov_search = ui.hover(hit::kSearchField, sx, sy, sw, shh);
        const bool show_search_foc = ds::show_focus_ring(ui, search_focused);
        const Color cap_bg = (show_search_foc || editing || hov_search) ? Color{36, 40, 46, 210} : kField;
        ui.rounded(sx, sy, sw, shh, kRadiusPill, cap_bg);
        ui.rounded_outline(sx, sy, sw, shh, kRadiusPill, 1,
                           editing ? kGlassBorderBright : Color{107, 117, 132, 64});
        ui.icon(Icon::Search, sx + 40, sy + shh / 2, 28, kText);
        const int qx = sx + 68;
        const int clear_s = 36, clear_x = sx + sw - 52, clear_y = sy + (shh - clear_s) / 2;
        const int qmax = std::max(120, clear_x - 14 - qx);
        if (l.query.empty()) {
            fit_text(ui, T("Search for games, people, and more"), qx,
                     vcenter(ui, sy, shh, kTypeTitle, Weight::Bold), kTypeTitle, 18, qmax,
                     Color{255, 255, 255, 148}, Weight::Bold);
        } else {
            const int qw = fit_text_raw(ui, l.query, qx, vcenter(ui, sy, shh, kTypeTitle, Weight::Bold),
                                        kTypeTitle, 18, qmax, kText, Weight::Bold);
            if (editing) {
                const float pf = motion::pulse_factor(t, motion ? motion->tier : MotionTier::Fluid);
                const uint8_t ca = static_cast<uint8_t>(std::lround(110.0f + 145.0f * pf));
                ui.rounded(std::min(qx + qw + 4, clear_x - 10), sy + 14, 3, shh - 28, 2, Color{255, 255, 255, ca});
            }
            const bool hov_clear = ui.hover(hit::kSearchClear, clear_x, clear_y, clear_s, clear_s);
            if (hov_clear) ui.rounded(clear_x, clear_y, clear_s, clear_s, clear_s / 2, kGlassButtonHover);
            ui.icon(Icon::Close, clear_x + clear_s / 2, clear_y + clear_s / 2, 24, muted_color(ui));
        }
        if (show_search_foc) ds::focus_ring(ui, sx, sy, sw, shh, kRadiusPill, 1.0f, kFocusRing);
        return;
    }

    // ---- LIBRARY SCREEN (/en-us/library) -----------------------------------------------------
    const int tab_y = is_tv ? kLibraryTabsY
                            : (cm.header_bottom + (is_phone_land || is_phone_port ? 6 : 10));
    const int tab_h = is_phone_port ? 46
                                    : (is_phone_land ? 40
                                                     : (is_tv ? kLibraryTabsH
                                                              : (mode == LayoutMode::TabletPortrait ? 56 : 54)));
    const int fy = is_tv ? 218 : (tab_y + tab_h + (is_phone_land ? 6 : (is_phone_port ? 8 : 10)));
    const int fh = is_phone_port ? 38 : (is_phone_land ? 36 : (is_tv ? 52 : 48));
    const int fy2 = fy + fh + (is_phone_port || is_phone_land ? 6 : (is_tv ? 10 : 8));
    const int section_y = grid_layout.metrics.section_y;
    const int grid_y0 = grid_layout.metrics.section_y + grid_layout.metrics.header_h;

    if (l.loading) {
        ui.shimmer_rect(M, tab_y, std::min(256, cw / 2), tab_h, kRadiusPill, shimmer, kStage);
        ui.shimmer_rect(M + 200, fy, std::min(168, cw / 3), fh, kRadiusPill, shimmer - 0.10f, kStage);
        for (int g = 0; g < 2; g++) {
            const int gy = section_y + g * (48 + card_h + 40);
            if (gy >= content_bottom_y(ui)) break;
            ui.shimmer_rect(M, gy + 4, 160, 24, 6, shimmer - 0.05f * static_cast<float>(g), kStage);
            for (int i = 0; i < cols; i++) {
                const int tx = M + i * (card_w + gap_x);
                ui.rounded(tx, gy + 48, card_w, card_h, kRadiusTile, kCard);
                ui.shimmer_rect(tx, gy + 48, card_w, card_h, kRadiusTile,
                                shimmer - static_cast<float>(i) * 0.05f - static_cast<float>(g) * 0.08f, kStage);
            }
        }
        draw_header(ui, sh, 3);
        return;
    }

    const bool hc = ui.high_contrast();
    const Color active_fill_rest = hc ? Color{28, 56, 34, 245} : Color{24, 42, 28, 225};
    const Color active_fill_focus = hc ? Color{40, 74, 48, 250} : Color{34, 60, 40, 242};
    const Color active_border = alpha(kBrandLime, hc ? 235 : 185);
    const Color inactive_border = hc ? kHairlineHighContrast : Color{107, 117, 132, 64};
    const int active_border_w = hc ? 2 : 1;

    // 1. Standalone XDS L2 Pill Tabs ("Recently played" | "My games" | "Owned" + count)
    const int tab_facets[3] = {0, 1, 5};
    const int tab_fs = is_phone_port ? 19 : (is_phone_land ? 19 : kTypeTitle);
    const int tab_pad_x = is_phone_port ? 16 : (is_phone_land ? 18 : 32);
    const int tab_gap = is_phone_port ? 8 : 16;
    char count_buf[64];
    snprintf(count_buf, sizeof count_buf, "%d %s", n, T("games"));
    const int count_w = is_phone_port ? 0 : ui.measure_raw(count_buf, kTypeBody, Weight::Regular) + 16;
    const int max_tabs_w = std::max(280, cw - count_w);
    int tx = is_tv ? (M + 16) : M;
    int raw_tabs_w = 0;
    int tab_ws[3] = {0, 0, 0};
    for (int idx = 0; idx < 3; ++idx) {
        tab_ws[idx] = ui.measure(library_filter_name(tab_facets[idx]), tab_fs, Weight::Bold) + 2 * tab_pad_x;
        raw_tabs_w += tab_ws[idx] + (idx > 0 ? tab_gap : 0);
    }
    if (raw_tabs_w > max_tabs_w) {
        const int avail = std::max(240, max_tabs_w - 2 * tab_gap);
        for (int idx = 0; idx < 3; ++idx) tab_ws[idx] = std::max(72, tab_ws[idx] * avail / raw_tabs_w);
    }
    for (int idx = 0; idx < 3; ++idx) {
        const int i = tab_facets[idx];
        const bool sel = catalog_filter_selected(l.filters, i);
        const bool focused = ds::show_focus_ring(ui, !sh.header_focused && l.focus == kLibraryFocusFilters && l.filter_cursor == i);
        const char *label = library_filter_name(i);
        const int w = tab_ws[idx];
        const bool hov = ui.hover(hit::kFilterBase + i, tx, tab_y, w, tab_h);
        if (sel) {
            ui.rounded(tx, tab_y, w, tab_h, kRadiusPill,
                       (focused || hov) ? active_fill_focus : active_fill_rest);
            ui.rounded_outline(tx, tab_y, w, tab_h, kRadiusPill, active_border_w, active_border);
        } else if (focused) {
            ui.rounded(tx, tab_y, w, tab_h, kRadiusPill, kGlassButtonFocus);
        } else if (hov) {
            ui.rounded(tx, tab_y, w, tab_h, kRadiusPill, kGlassButtonHover);
        }
        fit_text_raw(ui, label, tx + w / 2, vcenter(ui, tab_y, tab_h, tab_fs, Weight::Bold), tab_fs,
                     is_phone_port ? 14 : 15, w - 16, (sel || focused || hov) ? kText : muted_color(ui),
                     Weight::Bold, Align::Center);
        if (sel) {
            const int bar_h = 3;
            const int bar_w = std::max(28, w - 2 * tab_pad_x);
            ui.rounded(tx + (w - bar_w) / 2, tab_y + tab_h - bar_h - 4, bar_w, bar_h, 2, kBrandLime);
        }
        if (focused) ds::focus_ring(ui, tx, tab_y, w, tab_h, kRadiusPill, 1.0f, kFocusRing);
        tx += w + tab_gap;
    }
    if (!is_phone_port) {
        ui.text_raw(count_buf, right, vcenter(ui, tab_y, tab_h, kTypeBody, Weight::Regular), kTypeBody,
                    muted_color(ui), Weight::Regular, Align::Right);
    }

    // 2. Filter & Sort bar ("Filter by" + active count badge + 4 filter pills + Sort pill,
    //    plus compact Row 2: Touch, Mouse & keyboard, and Genre cycle chip).
    const bool is_recent = (l.filters & catalog_filter::kRecent) != 0;
    const char *row_lbl = is_recent ? T("Last played on") : T("Filter by");
    const int filter_facets[4] = {2, 3, 4, 6};  // Game Pass, Cloud gaming, Free to play, Favorites
    const int input_facets[2] = {8, 9};         // Touch, Mouse & keyboard
    const int active_filter_count = library_active_facet_count(l.filters, l.selected_genre);
    const std::string count_badge_lbl =
        active_filter_count > 0 ? std::to_string(active_filter_count) : std::string();
    const int badge_gap = 10;
    const int badge_fs = kTypeCaption;
    const int badge_h = std::max(28, ui.line_height(badge_fs, Weight::Bold) + 8);
    const int badge_w =
        active_filter_count > 0
            ? std::max(badge_h, ui.measure_raw(count_badge_lbl, badge_fs, Weight::Bold) + 16)
            : 0;
    const char *sort_lbl = library_sort_pill_label(l.sort);
    const bool sort_active = l.sort != LibrarySort::Default;
    const Weight sort_weight = sort_active ? Weight::Bold : Weight::Regular;
    const bool genre_active = !l.selected_genre.empty();
    const std::string genre_lbl =
        genre_active ? (std::string(T("Genre")) + ": " + l.selected_genre) : std::string(T("All genres"));
    const Weight genre_weight = genre_active ? Weight::Bold : Weight::Regular;

    const int icon_sz = is_phone_land ? 16 : 20;
    const int icon_gap = is_phone_land ? 6 : 8;

    auto draw_filter_pill = [&](int i, int px_p, int py_p, int pw_p, int ph_p, int fs, int pad_x) {
        const bool sel = catalog_filter_selected(l.filters, i);
        const bool is_fav = (i == 6);
        const bool focused = ds::show_focus_ring(ui, !sh.header_focused && l.focus == kLibraryFocusFilters && l.filter_cursor == i);
        const char *label = library_filter_name(i);
        const bool hov = ui.hover(hit::kFilterBase + i, px_p, py_p, pw_p, ph_p);
        const Color pill_fill =
            sel ? ((focused || hov) ? active_fill_focus : active_fill_rest)
                : ((focused || hov) ? kGlassButtonHover : kGlassButton);
        const Color pill_border = sel ? active_border : inactive_border;
        ui.rounded(px_p, py_p, pw_p, ph_p, kRadiusPill, pill_fill);
        ui.rounded_outline(px_p, py_p, pw_p, ph_p, kRadiusPill, sel ? active_border_w : 1, pill_border);
        int tx_pill = px_p + pad_x;
        if (is_fav) {
            ui.icon(sel ? Icon::Star : Icon::StarOutline, tx_pill + icon_sz / 2, py_p + ph_p / 2, icon_sz,
                    sel ? kBrandLime : kText);
            tx_pill += icon_sz + icon_gap;
        } else if (sel) {
            ui.icon(Icon::Check, tx_pill + icon_sz / 2, py_p + ph_p / 2, icon_sz, kBrandLime);
            tx_pill += icon_sz + icon_gap;
        }
        const int max_tw = std::max(24, px_p + pw_p - pad_x - tx_pill);
        const Weight wgt = sel ? Weight::Bold : Weight::Regular;
        fit_text_raw(ui, label, tx_pill, vcenter(ui, py_p, ph_p, fs, wgt), fs, is_phone_port ? 12 : 13,
                     max_tw, kText, wgt);
        if (focused) ds::focus_ring(ui, px_p, py_p, pw_p, ph_p, kRadiusPill, 1.0f, kFocusRing);
    };

    auto draw_genre_pill = [&](int gx_p, int gy_p, int gw_p, int gh_p, int fs, int pad_x) {
        const bool focused = ds::show_focus_ring(
            ui, !sh.header_focused && l.focus == kLibraryFocusFilters &&
                    l.filter_cursor == application::library_filter_nav::kGenre);
        const bool hov = ui.hover(hit::kLibraryGenre, gx_p, gy_p, gw_p, gh_p);
        const Color pill_fill =
            genre_active ? ((focused || hov) ? active_fill_focus : active_fill_rest)
                         : ((focused || hov) ? kGlassButtonHover : kGlassButton);
        const Color pill_border = genre_active ? active_border : inactive_border;
        ui.rounded(gx_p, gy_p, gw_p, gh_p, kRadiusPill, pill_fill);
        ui.rounded_outline(gx_p, gy_p, gw_p, gh_p, kRadiusPill, genre_active ? active_border_w : 1,
                           pill_border);
        int tx_pill = gx_p + pad_x;
        if (genre_active) {
            ui.icon(Icon::Check, tx_pill + icon_sz / 2, gy_p + gh_p / 2, icon_sz, kBrandLime);
            tx_pill += icon_sz + icon_gap;
        }
        const int max_gw = std::max(24, gx_p + gw_p - pad_x - tx_pill);
        fit_text_raw(ui, genre_lbl, tx_pill, vcenter(ui, gy_p, gh_p, fs, genre_weight), fs,
                     is_phone_port ? 12 : 13, max_gw, kText, genre_weight);
        if (focused) ds::focus_ring(ui, gx_p, gy_p, gw_p, gh_p, kRadiusPill, 1.0f, kFocusRing);
    };

    auto draw_sort_pill = [&](int sx_p, int sy_p, int sw_p, int sh_p, int fs, int pad_x) {
        const bool focused = ds::show_focus_ring(ui, !sh.header_focused && l.focus == kLibraryFocusFilters && l.filter_cursor == 7);
        const bool hov = ui.hover(hit::kLibrarySort, sx_p, sy_p, sw_p, sh_p);
        const Color pill_fill =
            sort_active ? ((focused || hov) ? active_fill_focus : active_fill_rest)
                        : ((focused || hov) ? kGlassButtonHover : kGlassButton);
        const Color pill_border = sort_active ? active_border : inactive_border;
        ui.rounded(sx_p, sy_p, sw_p, sh_p, kRadiusPill, pill_fill);
        ui.rounded_outline(sx_p, sy_p, sw_p, sh_p, kRadiusPill, sort_active ? active_border_w : 1,
                           pill_border);
        const int sx_icon = sx_p + pad_x;
        ui.icon(Icon::Sort, sx_icon + icon_sz / 2, sy_p + sh_p / 2, icon_sz, sort_active ? kBrandLime : kText);
        const int sx_txt = sx_icon + icon_sz + icon_gap;
        const int max_sw = std::max(24, sx_p + sw_p - pad_x - sx_txt);
        fit_text_raw(ui, sort_lbl, sx_txt, vcenter(ui, sy_p, sh_p, fs, sort_weight), fs,
                     is_phone_port ? 12 : 13, max_sw, kText, sort_weight);
        if (focused) ds::focus_ring(ui, sx_p, sy_p, sw_p, sh_p, kRadiusPill, 1.0f, kFocusRing);
    };

    if (is_phone_port) {
        // 3-row compact wrapped touch filter bar on PhonePortrait, proportionally clamped so DE/RU +
        // Extra Large text scale NEVER overflow cw.
        const int pfs = 16;
        const int ppad = 12;
        const int pgap = 8;
        auto fit_three_widths = [&](int ws[3]) {
            const int avail = std::max(180, cw - 2 * pgap);
            const int sum = ws[0] + ws[1] + ws[2];
            if (sum > avail) {
                int used = 0;
                for (int idx = 0; idx < 3; ++idx) {
                    ws[idx] = (idx < 2) ? std::max(60, ws[idx] * avail / sum) : std::max(60, avail - used);
                    used += ws[idx];
                }
            }
        };

        int row1_ws[3] = {0, 0, 0};
        for (int idx = 0; idx < 3; ++idx) {
            const int facet = filter_facets[idx];
            const bool sel = catalog_filter_selected(l.filters, facet);
            const Weight wgt = sel ? Weight::Bold : Weight::Regular;
            const int extra = sel ? (icon_sz + icon_gap) : 0;
            row1_ws[idx] = ppad + extra + ui.measure_raw(library_filter_name(facet), pfs, wgt) + ppad;
        }
        fit_three_widths(row1_ws);
        int row1_x = M;
        const int row1_y = fy;
        const int row2_y = fy2;
        const int row3_y = fy2 + fh + 6;
        for (int idx = 0; idx < 3; ++idx) {
            draw_filter_pill(filter_facets[idx], row1_x, row1_y, row1_ws[idx], fh, pfs, ppad);
            row1_x += row1_ws[idx] + pgap;
        }

        // Row 2: Favorites + Sort + active count badge (matches D-pad row order above Touch/KBM/Genre).
        int row2_x = M;
        const int fav_raw = ppad + icon_sz + icon_gap +
                            ui.measure_raw(library_filter_name(6), pfs,
                                           catalog_filter_selected(l.filters, 6) ? Weight::Bold : Weight::Regular) +
                            ppad;
        const int sort_raw = ppad + icon_sz + icon_gap + ui.measure_raw(sort_lbl, pfs, sort_weight) + ppad;
        const int badge_reserve = active_filter_count > 0 ? (badge_w + pgap) : 0;
        const int row2_avail = std::max(180, cw - pgap - badge_reserve);
        int fav_w = fav_raw;
        int sort_w_p = sort_raw;
        if (fav_w + sort_w_p > row2_avail) {
            fav_w = std::max(80, fav_raw * row2_avail / (fav_raw + sort_raw));
            sort_w_p = std::max(96, row2_avail - fav_w);
        }
        draw_filter_pill(6, row2_x, row2_y, fav_w, fh, pfs, ppad);
        row2_x += fav_w + pgap;
        draw_sort_pill(row2_x, row2_y, sort_w_p, fh, pfs, ppad);
        if (active_filter_count > 0) {
            const int bx = right - badge_w;
            const int by = row2_y + (fh - badge_h) / 2;
            if (bx > row2_x + sort_w_p + 4) {
                ui.rounded(bx, by, badge_w, badge_h, badge_h / 2, active_fill_rest);
                ui.rounded_outline(bx, by, badge_w, badge_h, badge_h / 2, active_border_w, active_border);
                ui.text_raw(count_badge_lbl, bx + badge_w / 2, vcenter(ui, by, badge_h, badge_fs, Weight::Bold),
                            badge_fs, kBrandLime, Weight::Bold, Align::Center);
            }
        } else if (right - (row2_x + sort_w_p) > ui.measure_raw(count_buf, kTypeCaption, Weight::Regular) + 12) {
            ui.text_raw(count_buf, right, vcenter(ui, row2_y, fh, kTypeCaption, Weight::Regular),
                        kTypeCaption, muted_color(ui), Weight::Regular, Align::Right);
        }

        // Row 3: Touch, Mouse & keyboard, and Genre directly above the game grid.
        int row3_ws[3] = {0, 0, 0};
        for (int idx = 0; idx < 2; ++idx) {
            const int facet = input_facets[idx];
            const bool sel = catalog_filter_selected(l.filters, facet);
            const Weight wgt = sel ? Weight::Bold : Weight::Regular;
            const int extra = sel ? (icon_sz + icon_gap) : 0;
            row3_ws[idx] = ppad + extra + ui.measure_raw(library_filter_name(facet), pfs, wgt) + ppad;
        }
        row3_ws[2] = ppad + (genre_active ? (icon_sz + icon_gap) : 0) +
                     ui.measure_raw(genre_lbl, pfs, genre_weight) + ppad;
        fit_three_widths(row3_ws);
        int row3_x = M;
        draw_filter_pill(input_facets[0], row3_x, row3_y, row3_ws[0], fh, pfs, ppad);
        row3_x += row3_ws[0] + pgap;
        draw_filter_pill(input_facets[1], row3_x, row3_y, row3_ws[1], fh, pfs, ppad);
        row3_x += row3_ws[1] + pgap;
        draw_genre_pill(row3_x, row3_y, row3_ws[2], fh, pfs, ppad);
    } else {
        // Fit all 4 filter pills + Sort pill within [M, right] without overlap in any locale/text scale.
        int pill_fs = is_phone_land ? 18 : 22;
        int fgap = 12;
        int fpad = 20;
        int lbl_gap = 16;
        bool show_row_lbl = true;
        int row_lbl_w = 0;
        int pill_w[4] = {0, 0, 0, 0};
        int sort_w = 0;

        auto measure_bar = [&](int fs, int pad, int gap, bool with_lbl) {
            row_lbl_w = with_lbl ? ui.measure_raw(row_lbl, fs, Weight::Regular) : 0;
            const int lbl_badge_w = (with_lbl && badge_w > 0) ? (badge_gap + badge_w) : 0;
            int total = with_lbl ? (row_lbl_w + lbl_badge_w + lbl_gap) : 0;
            for (int idx = 0; idx < 4; ++idx) {
                const int facet = filter_facets[idx];
                const bool sel = catalog_filter_selected(l.filters, facet);
                const Weight wgt = sel ? Weight::Bold : Weight::Regular;
                const int lw = ui.measure_raw(library_filter_name(facet), fs, wgt);
                const int extra_icon = (facet == 6 || sel) ? (icon_sz + icon_gap) : 0;
                pill_w[idx] = pad + extra_icon + lw + pad;
                total += pill_w[idx] + gap;
            }
            const int sw = ui.measure_raw(sort_lbl, fs, sort_weight);
            sort_w = pad + icon_sz + icon_gap + sw + pad;
            total += sort_w;
            return total;
        };

        static constexpr int kTryFs[4] = {22, 20, 18, 16};
        bool fitted = false;
        for (int fs : kTryFs) {
            if (is_phone_land && fs > 18) continue;
            if (measure_bar(fs, 20, 12, true) <= cw) {
                pill_fs = fs;
                fpad = 20;
                fgap = 12;
                show_row_lbl = true;
                fitted = true;
                break;
            }
            if (measure_bar(fs, 14, 8, true) <= cw) {
                pill_fs = fs;
                fpad = 14;
                fgap = 8;
                show_row_lbl = true;
                fitted = true;
                break;
            }
        }
        if (!fitted) {
            pill_fs = 16;
            fpad = 12;
            fgap = 8;
            show_row_lbl = false;
            const int total = measure_bar(pill_fs, fpad, fgap, false);
            if (total > cw) {
                const int avail = std::max(300, cw - 4 * fgap);
                const int sum_w = pill_w[0] + pill_w[1] + pill_w[2] + pill_w[3] + sort_w;
                if (sum_w > avail) {
                    for (int idx = 0; idx < 4; ++idx) pill_w[idx] = std::max(68, pill_w[idx] * avail / sum_w);
                    sort_w = std::max(90, avail - (pill_w[0] + pill_w[1] + pill_w[2] + pill_w[3]));
                }
            }
        }

        int fx = M;
        int row2_start_x = M;
        if (show_row_lbl) {
            ui.text_raw(row_lbl, fx, vcenter(ui, fy, fh, pill_fs, Weight::Regular), pill_fs,
                        muted_color(ui), Weight::Regular);
            fx += row_lbl_w;
            if (badge_w > 0) {
                fx += badge_gap;
                const int by = fy + (fh - badge_h) / 2;
                ui.rounded(fx, by, badge_w, badge_h, badge_h / 2, active_fill_rest);
                ui.rounded_outline(fx, by, badge_w, badge_h, badge_h / 2, active_border_w, active_border);
                ui.text_raw(count_badge_lbl, fx + badge_w / 2, vcenter(ui, by, badge_h, badge_fs, Weight::Bold),
                            badge_fs, kBrandLime, Weight::Bold, Align::Center);
                fx += badge_w;
            }
            fx += lbl_gap;
            row2_start_x = fx;
        }
        for (int idx = 0; idx < 4; ++idx) {
            draw_filter_pill(filter_facets[idx], fx, fy, pill_w[idx], fh, pill_fs, fpad);
            fx += pill_w[idx] + fgap;
        }
        const int sort_x = std::max(fx, right - sort_w);
        const int clamped_sort_w = std::min(sort_w, std::max(80, right - sort_x));
        draw_sort_pill(sort_x, fy, clamped_sort_w, fh, pill_fs, fpad);

        // Row 2: Touch, Mouse & keyboard, and Genre cycle chip (clamped strictly inside [M, right]).
        int r2_w[3] = {0, 0, 0};
        for (int idx = 0; idx < 2; ++idx) {
            const int facet = input_facets[idx];
            const bool sel = catalog_filter_selected(l.filters, facet);
            const Weight wgt = sel ? Weight::Bold : Weight::Regular;
            const int extra = sel ? (icon_sz + icon_gap) : 0;
            r2_w[idx] = fpad + extra + ui.measure_raw(library_filter_name(facet), pill_fs, wgt) + fpad;
        }
        r2_w[2] = fpad + (genre_active ? (icon_sz + icon_gap) : 0) +
                  ui.measure_raw(genre_lbl, pill_fs, genre_weight) + fpad;
        const int r2_sum = r2_w[0] + r2_w[1] + r2_w[2] + 2 * fgap;
        int r2_x = (row2_start_x + r2_sum <= right) ? row2_start_x : M;
        const int r2_avail = std::max(240, right - r2_x - 2 * fgap);
        const int r2_pills_sum = r2_w[0] + r2_w[1] + r2_w[2];
        if (r2_pills_sum > r2_avail) {
            int used = 0;
            for (int idx = 0; idx < 3; ++idx) {
                r2_w[idx] = (idx < 2) ? std::max(72, r2_w[idx] * r2_avail / r2_pills_sum)
                                      : std::max(80, r2_avail - used);
                used += r2_w[idx];
            }
        }
        draw_filter_pill(input_facets[0], r2_x, fy2, r2_w[0], fh, pill_fs, fpad);
        r2_x += r2_w[0] + fgap;
        draw_filter_pill(input_facets[1], r2_x, fy2, r2_w[1], fh, pill_fs, fpad);
        r2_x += r2_w[1] + fgap;
        draw_genre_pill(r2_x, fy2, r2_w[2], fh, pill_fs, fpad);
    }

    // 3. Tile Grid powered by single-source LibraryGridLayout (chronological groups never reflow to flat).
    const int focus_idx = (l.focus >= 1 && l.focus <= n) ? (l.focus - 1) : -1;
    const int saved = std::clamp(std::max(1, l.saved_focus) - 1, 0, std::max(0, n - 1));
    if (n == 0) {
        if ((l.filters & catalog_filter::kFavorites) != 0 && l.query.empty()) {
            empty_panel(ui, Icon::StarOutline, "No favorite games yet",
                        "Open any game and select Favorite to pin it here.", M, grid_y0, cw, 320);
        } else {
            empty_panel(ui, Icon::Cloud, "No games match this filter", "Try another filter.", M, grid_y0,
                        cw, 320);
        }
    } else {
        const application::LibraryGridLayout &layout = grid_layout;
        const int scroll_row = layout.scroll_row_for_focus(l.scroll_row, focus_idx >= 0 ? focus_idx : saved);
        const int64_t meta_now = is_recent ? l.now_epoch : 0;

        auto heading_for_group = [&](int grp_idx) -> const char * {
            if (!layout.metrics.grouped) {
                if ((l.filters & catalog_filter::kFavorites) != 0) return T("Favorites");
                if (is_recent) {
                    if (l.sort == LibrarySort::Default && l.now_epoch > 0) {
                        const char *b = recency_bucket_label(l.titles.front().last_played_epoch, l.now_epoch);
                        return (b && *b) ? b : T("Recently played");
                    }
                    return T("Recently played");
                }
                if ((l.filters & catalog_filter::kOwned) != 0) return T("Owned");
                return T("My games");
            }
            return recency_bucket_heading(layout.groups[static_cast<size_t>(grp_idx)].bucket);
        };

        // Continuous pixel-scrolled clipped grid on portable layouts; exact row-snapped layout on TV.
        if (!is_tv) {
            const int max_scroll = layout.max_scroll_px();
            const int eff_scroll_px = layout.effective_portable_scroll_px(
                false, l.touch_scroll_active, l.scroll_px, l.scroll_row, l.focus, l.saved_focus);
            const int clip_top = section_y;
            const int clip_bottom = content_bottom_y(ui);
            const int draw_clip_top = (eff_scroll_px > 0) ? clip_top : (clip_top - 4);
            int focus_draw = -1;
            application::LibraryGridCell focus_cell{};
            {
                ScopedClipRect clip(ui, 0, draw_clip_top, W, std::max(0, clip_bottom - draw_clip_top));
                for (int r = 0; r < layout.row_count(); ++r) {
                    const auto &row = layout.rows[static_cast<size_t>(r)];
                    const int row_y = layout.row_y_px(r, eff_scroll_px);
                    const int hy = row.starts_group ? layout.row_header_y_px(r, eff_scroll_px) : row_y;
                    if (row_y + card_h <= draw_clip_top) continue;
                    if ((row.starts_group ? hy : row_y) >= clip_bottom) break;
                    if (row.starts_group && hy + 40 > draw_clip_top && hy < clip_bottom) {
                        ui.text_raw(heading_for_group(row.group_index), M, hy, kTypeTitle,
                                    muted_color(ui), Weight::Bold);
                    }
                    for (int c = 0; c < row.count; ++c) {
                        const int idx = row.start_index + c;
                        const auto cell = layout.cell_for_index_px(idx, eff_scroll_px);
                        if (idx == focus_idx) {
                            focus_draw = idx;
                            focus_cell = cell;
                            continue;
                        }
                        const bool hov = hover_clipped(ui, hit::kTitleBase + idx, cell.x, cell.y,
                                                       cell.w, cell.h, clip_top, clip_bottom);
                        home_jump_card_meta(ui, l.titles[static_cast<size_t>(idx)], cell.x, cell.y,
                                            cell.w, cell.h, false, hov, kStage, meta_now, motion, t);
                    }
                }
                if (focus_draw >= 0) {
                    hover_clipped(ui, hit::kTitleBase + focus_draw, focus_cell.x, focus_cell.y,
                                  focus_cell.w, focus_cell.h, clip_top, clip_bottom);
                    home_jump_card_meta(ui, l.titles[static_cast<size_t>(focus_draw)], focus_cell.x,
                                        focus_cell.y, focus_cell.w, focus_cell.h, true, false, kStage,
                                        meta_now, motion, t);
                }
            }
            if (max_scroll > 0) {
                const int content_h = std::max(0, layout.content_bottom_unscrolled() - section_y);
                const int viewport_h = std::max(1, layout.metrics.viewport_bottom - section_y);
                const int sb_x = std::min(W - safe.right - 8, right + 8);
                draw_slim_scrollbar(ui, sb_x, section_y, std::max(40, clip_bottom - section_y - 8),
                                    viewport_h, content_h, eff_scroll_px);
            }
        } else {
            // Sticky section heading when scrolled onto a continuation row inside a group.
            if (scroll_row < layout.row_count() && !layout.rows[static_cast<size_t>(scroll_row)].starts_group) {
                const int g = layout.rows[static_cast<size_t>(scroll_row)].group_index;
                ui.text_raw(heading_for_group(g), M, section_y, kTypeTitle, muted_color(ui), Weight::Bold);
            }

            int focus_draw = -1;
            application::LibraryGridCell focus_cell{};
            const int draw_bottom = H + 24;
            for (int r = scroll_row; r < layout.row_count(); ++r) {
                const auto &row = layout.rows[static_cast<size_t>(r)];
                const int row_y = layout.row_y(r, scroll_row);
                if (row_y >= draw_bottom) break;
                if (row.starts_group) {
                    const int hy = layout.row_header_y(r, scroll_row);
                    if (hy >= section_y - 4 && hy < draw_bottom) {
                        ui.text_raw(heading_for_group(row.group_index), M, hy, kTypeTitle, muted_color(ui),
                                    Weight::Bold);
                    }
                }
                for (int c = 0; c < row.count; ++c) {
                    const int idx = row.start_index + c;
                    const auto cell = layout.cell_for_index(idx, scroll_row);
                    if (idx == focus_idx) {
                        focus_draw = idx;
                        focus_cell = cell;
                        continue;
                    }
                    const bool hov = ui.hover(hit::kTitleBase + idx, cell.x, cell.y, cell.w, cell.h);
                    home_jump_card_meta(ui, l.titles[static_cast<size_t>(idx)], cell.x, cell.y, cell.w, cell.h,
                                        false, hov, kStage, meta_now, motion, t);
                }
            }
            if (focus_draw >= 0) {
                ui.hover(hit::kTitleBase + focus_draw, focus_cell.x, focus_cell.y, focus_cell.w, focus_cell.h);
                home_jump_card_meta(ui, l.titles[static_cast<size_t>(focus_draw)], focus_cell.x, focus_cell.y,
                                    focus_cell.w, focus_cell.h, true, false, kStage, meta_now, motion, t);
            }
        }
    }

    if (is_tv && l.scroll_row > 0) {
        ui.vertical_scrim(0, 0, W, kHeaderGradientH, 0.0f, 0.65f, 1.0f, 220, 140, 0);
    }
    draw_header(ui, sh, 3);
}

uint64_t library_backdrop_key(Ui &ui, const LibraryState &l, const Shell &sh) {
    uint64_t k = backdrop_base_key(ui);
    hash_shell_header(k, sh);
    const int n = static_cast<int>(l.titles.size());
    hash_mix(k, l.loading ? 1u : 0u);
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.focus)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.saved_focus)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.scroll_row)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.scroll_px)));
    hash_mix(k, l.touch_scroll_active ? 1u : 0u);
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.filter_cursor)));
    hash_mix(k, l.search_mode ? 1u : 0u);
    hash_mix(k, l.keyboard_open ? 1u : 0u);
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.key_focus)));
    hash_mix(k, static_cast<uint64_t>(l.filters));
    hash_mix(k, static_cast<uint64_t>(l.sort));
    hash_mix(k, static_cast<uint64_t>(l.now_epoch / 60));
    hash_mix(k, static_cast<uint64_t>(n));
    for (int i = 0; i < 7; i++)
        hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.facet_counts[i])));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.touch_count)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(l.mouse_keyboard_count)));
    hash_text(k, l.selected_genre);
    hash_mix(k, static_cast<uint64_t>(l.available_genres.size()));
    hash_text(k, l.query);
    const LayoutMode mode = ui.layout_mode();
    const application::LibraryGridLayout layout =
        library_grid_layout(l, ui.height(), -1, ui.width(), ui.safe_insets(), mode);
    const int focus_idx = (l.focus >= 1 && l.focus <= n) ? l.focus - 1 : -1;
    const int saved = std::clamp(std::max(1, l.saved_focus) - 1, 0, std::max(0, n - 1));
    if (mode != LayoutMode::Tv) {
        const int eff_px = layout.effective_portable_scroll_px(
            l.keyboard_open, l.touch_scroll_active, l.scroll_px, l.scroll_row, l.focus, l.saved_focus);
        hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(eff_px)));
        const auto vis = layout.visible_index_range_px(eff_px);
        for (int i = vis.start; i < vis.end; i++) hash_title_tile(k, l.titles[static_cast<size_t>(i)]);
    } else {
        const int scroll_row =
            l.keyboard_open ? 0 : layout.scroll_row_for_focus(l.scroll_row, focus_idx >= 0 ? focus_idx : saved);
        hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(scroll_row)));
        const auto vis = layout.visible_index_range(scroll_row);
        for (int i = vis.start; i < vis.end; i++) hash_title_tile(k, l.titles[static_cast<size_t>(i)]);
    }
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
    draw_shell_overlay(ui, sh, t, op, motion ? motion->tier : MotionTier::Fluid);
}

// Exact xbox-tv-ui-port 4-row TV OSK layout (40 keys: 1..0, Q..P, A..L + BKSP, Z..M + SPACE + CLEAR + DONE).
std::vector<std::vector<std::string>> keyboard_rows() {
    return {{"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"},
            {"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P"},
            {"A", "S", "D", "F", "G", "H", "J", "K", "L", "BKSP"},
            {"Z", "X", "C", "V", "B", "N", "M", "SPACE", "CLEAR", "DONE"}};
}

}  // namespace xs::screens
