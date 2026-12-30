// XDS Full-Screen Two-Pane Settings: 456px #17191B left rail + #060709 right pane with
// grouped r=20 XDS setting cards, smooth toggles/steppers, contextual right-side help card
// positioned clear of live PiP, and notify-only Update Available QR modal.
#include "screens_internal.hpp"
#include "design_system.hpp"
#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>
#include "i18n.hpp"
#include "application/update_check.hpp"

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

const char *setting_group_label(int group) {
    static const char *const names[] = {"Audio & video", "Streaming", "Input", "Account"};
    return T(names[std::clamp(group, 0, 3)]);
}

namespace {

Icon setting_group_icon(int group) {
    switch (std::clamp(group, 0, 3)) {
        case 0: return Icon::Audio;
        case 1: return Icon::Wifi;
        case 2: return Icon::Controller;
        case 3: return Icon::Info;
        default: return Icon::Settings;
    }
}

void draw_stepper_slider(Ui &ui, int x, int y, int w, int h, float norm, const std::string &value,
                         bool focused, bool editing) {
    const float p = std::clamp(norm, 0.0f, 1.0f);
    const StepperSliderLayout sl = compute_stepper_slider_layout(x, w, editing);
    const int track_h = editing ? kSettingsSliderH + 2 : kSettingsSliderH;
    const int track_y = y + (h - track_h) / 2;
    if (editing) {
        ui.icon(Icon::ChevronLeft, sl.left_chevron_cx, y + h / 2, sl.chevron_size, kAccentHighlight);
        ui.icon(Icon::ChevronRight, sl.right_chevron_cx, y + h / 2, sl.chevron_size, kAccentHighlight);
    }
    if (sl.track_w > 0) {
        ui.progress_bar(sl.track_x, track_y, sl.track_w, track_h, p,
                        editing ? Color{255, 255, 255, 64} : Color{255, 255, 255, 36},
                        editing ? kAccentHighlight : (focused ? kAccentCtaHover : kAccentCta));
        const int knob = editing ? kSettingsSliderThumb + 4 : kSettingsSliderThumb;
        const int kx = std::clamp(sl.track_x + static_cast<int>(std::lround(sl.track_w * p)) - knob / 2,
                                  sl.track_x, std::max(sl.track_x, sl.track_x + sl.track_w - knob));
        const int ky = y + (h - knob) / 2;
        ui.rounded(kx, ky, knob, knob, knob / 2, kText);
        if (editing) ui.rounded_outline(kx, ky, knob, knob, knob / 2, 2, kAccentCta);
    }
    fit_text_raw(ui, value, sl.label_x_right, vcenter(ui, y, h, kTypeCaption, Weight::Bold), kTypeCaption,
                 w < 260 ? 12 : 14, sl.label_max_w,
                 editing ? kAccentHighlight : (focused ? kText : kTextSoft), Weight::Bold, Align::Right);
}

}  // namespace

void draw_toggle(Ui &ui, int x, int y, bool on) {
    const int sw = kSettingsToggleW, sh = kSettingsToggleH;
    ui.rounded(x, y, sw, sh, sh / 2, on ? kAccentCta : Color{58, 62, 70, 255});
    const int knob = sh - 8;
    const int margin = 4;
    const int kx = on ? x + sw - knob - margin : x + margin;
    ui.rounded(kx, y + margin, knob, knob, knob / 2, kText);
}

struct SettingRowLayout {
    int index = -1;
    int y = 0;
    int h = 0;
    bool toggle = false;
    bool slider = false;
    WrappedLines label_lines;
};

struct SettingsLayoutResult {
    std::vector<SettingRowLayout> rows;
    SettingsScrollMetrics metrics;
    int focus_pos_idx = 0;
    bool portrait = false;
    bool show_help = false;
    int lw = 0;
    int right_pad = 0;
    int list_x = 0;
    int list_w = 0;
    int hx = 0;
    int M = 0;
    int right = 0;
    int cw = 0;
    int hdr_y = 0;
    int close_s = 0;
    int strip_y = 0;
    int strip_h = 0;
};

SettingsLayoutResult build_settings_layout(Ui &ui, const std::vector<SettingRow> &rows,
                                           int category, int focus, int slide_y) {
    SettingsLayoutResult out;
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const int usable_w = std::max(320, W - safe.left - safe.right);

    if (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait) {
        out.portrait = true;
        const bool phone = (mode == LayoutMode::PhonePortrait);
        out.M = safe.left + (phone ? 24 : 40);
        out.right = W - safe.right - (phone ? 24 : 40);
        out.cw = std::max(300, out.right - out.M);
        out.hdr_y = slide_y + safe.top + (phone ? 18 : 28);
        out.close_s = phone ? 64 : 56;
        out.strip_y = out.hdr_y + out.close_s + (phone ? 18 : 24);
        out.strip_h = phone ? 68 : 64;

        int cur_y = 0;
        const int row_gap = 12;
        for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
            const SettingRow &row = rows[static_cast<size_t>(i)];
            if (row.group != category) continue;
            SettingRowLayout item;
            item.index = i;
            item.toggle = row.toggle;
            item.slider = !row.action && !row.toggle && row.value_index >= 0 && row.value_count > 1;
            const int control_w = item.toggle ? 84 : (item.slider ? 220 : 210);
            const int text_w = std::max(180, out.cw - 48 - control_w - 16);
            item.label_lines = wrap_lines(ui, T(row.label.c_str()), kTypeTitle, text_w, Weight::Bold);
            const int lh = wrap_height(ui, item.label_lines, kTypeTitle, 4, Weight::Bold);
            int help_reserve = 0;
            if (!row.help.empty()) {
                const WrappedLines hl = wrap_lines(ui, T(row.help.c_str()), 19, text_w, Weight::Regular);
                const int hcount = hl ? std::min<int>(static_cast<int>(hl->size()), 2) : 0;
                if (hcount > 0) {
                    help_reserve = 6 + hcount * ui.line_height(19, Weight::Regular) +
                                   std::max(0, hcount - 1) * 2;
                }
            }
            item.h = std::max(phone ? 94 : 92, lh + help_reserve + 36);
            item.y = cur_y;
            if (i == focus) {
                out.focus_pos_idx = static_cast<int>(out.rows.size());
                out.metrics.focus_row_y = item.y;
                out.metrics.focus_row_h = item.h;
                out.metrics.has_focus_row = true;
            }
            cur_y += item.h + row_gap;
            out.rows.push_back(std::move(item));
        }

        out.metrics.list_top = out.strip_y + out.strip_h + 22;
        out.metrics.bottom_lim = H - safe.bottom - 16;
        out.metrics.avail_h = std::max(120, out.metrics.bottom_lim - out.metrics.list_top);
        out.metrics.content_h = cur_y;
        out.metrics.max_scroll_px = std::max(0, cur_y - out.metrics.avail_h);
        if (out.metrics.max_scroll_px > 0 && !out.rows.empty()) {
            const auto &fi = out.rows[static_cast<size_t>(out.focus_pos_idx)];
            out.metrics.focus_centered_scroll_px =
                std::clamp(fi.y + fi.h / 2 - out.metrics.avail_h / 2, 0, out.metrics.max_scroll_px);
        }
        return out;
    }

    const bool is_phone_land = (mode == LayoutMode::PhoneLandscape);
    // Keep help card hidden below 1720px usable width so list_w >= 676 always separates label & slider.
    out.show_help = !is_phone_land && usable_w >= 1720;
    out.lw = (out.show_help ? kSettingsLeftW : (is_phone_land ? 264 : std::max(280, usable_w * 28 / 100))) +
             safe.left;
    out.right_pad = (is_phone_land ? 28 : 52) + safe.right;
    out.list_x = out.lw + (is_phone_land ? 32 : 64);
    out.hx = W - out.right_pad - 424;
    out.list_w = out.show_help ? std::max(360, out.hx - 48 - out.list_x)
                               : std::max(360, W - out.right_pad - out.list_x);

    out.rows.reserve(rows.size());
    int rel_y = 0;
    const int row_gap = is_phone_land ? 10 : 14;
    for (int i = 0; i < static_cast<int>(rows.size()); i++) {
        const SettingRow &row = rows[static_cast<size_t>(i)];
        if (row.group != category) continue;
        SettingRowLayout item;
        item.index = i;
        item.toggle = row.toggle;
        item.slider = !row.action && !row.toggle && row.value_index >= 0 && row.value_count > 1;
        const int control_reserve = item.slider ? 344 : (item.toggle ? 120 : 210);
        const int label_w = std::max(240, out.list_w - 56 - control_reserve);
        item.label_lines = wrap_lines(ui, T(row.label.c_str()), kTypeTitle, label_w, Weight::Bold);
        const int label_h = wrap_height(ui, item.label_lines, kTypeTitle, 4, Weight::Bold);
        item.h = is_phone_land ? std::max(72, label_h + 26) : std::max(84, label_h + 36);
        item.y = rel_y;
        if (i == focus) {
            out.focus_pos_idx = static_cast<int>(out.rows.size());
            out.metrics.focus_row_y = item.y;
            out.metrics.focus_row_h = item.h;
            out.metrics.has_focus_row = true;
        }
        rel_y += item.h + row_gap;
        out.rows.push_back(std::move(item));
    }

    out.metrics.list_top = slide_y + (is_phone_land ? 92 : 156);
    out.metrics.bottom_lim = H - safe.bottom - 14;
    out.metrics.avail_h = std::max(120, out.metrics.bottom_lim - out.metrics.list_top);
    out.metrics.content_h = rel_y;
    out.metrics.max_scroll_px = std::max(0, rel_y - out.metrics.avail_h);
    if (out.metrics.max_scroll_px > 0 && !out.rows.empty()) {
        const auto &fi = out.rows[static_cast<size_t>(out.focus_pos_idx)];
        out.metrics.focus_centered_scroll_px =
            std::clamp(fi.y + fi.h / 2 - out.metrics.avail_h / 2, 0, out.metrics.max_scroll_px);
    }
    return out;
}

SettingsScrollMetrics settings_scroll_metrics(Ui &ui, const std::vector<SettingRow> &rows,
                                              int category, int focus) {
    return build_settings_layout(ui, rows, category, focus, 0).metrics;
}

void settings_window(Ui &ui, const std::vector<SettingRow> &rows, const SettingsState &v, bool interactive,
                     float progress = 1.0f) {
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const bool is_tv = (mode == LayoutMode::Tv);
    const float p = motion::clamp01(progress);
    const int slide_y = static_cast<int>(std::lround((1.0f - p) * 20.0f));

    // Clear the full physical EGL framebuffer (and drop retained Home/Library layer VRAM)
    // so non-16:9 margins and Android GLES2 TBDR tiles never show stale/uninitialized noise.
    ui.release_cached_layer();
    ui.clear(kStage);

    const SettingsLayoutResult lo = build_settings_layout(ui, rows, v.category, v.focus, slide_y);
    const SettingsScrollMetrics &sm = lo.metrics;

    if (lo.portrait) {
        // Portrait Settings: Top header + horizontal category pill strip + full-width touch rows
        // with inline help subtitles (zero right-side help column clipping).
        const bool phone = (mode == LayoutMode::PhonePortrait);
        const int M = lo.M;
        const int right = lo.right;
        const int cw = lo.cw;
        const int bottom_lim = sm.bottom_lim;

        const int hdr_y = lo.hdr_y;
        const int close_s = lo.close_s;
        const int close_x = right - close_s;
        const bool hov_close = interactive && ui.hover(hit::kSettingClose, close_x, hdr_y, close_s, close_s);
        ui.rounded(close_x, hdr_y, close_s, close_s, kRadiusPill, hov_close ? kGlassButtonHover : kGlassButton);
        ui.icon(Icon::Close, close_x + close_s / 2, hdr_y + close_s / 2, 26, kText);
        ui.text(T("Settings"), M, vcenter(ui, hdr_y, close_s, phone ? 40 : kTypePageTitle, Weight::Bold),
                phone ? 40 : kTypePageTitle, kText, Weight::Bold);

        // Horizontal category pill strip (4 categories evenly fitted in cw).
        const int strip_y = lo.strip_y;
        const int strip_h = lo.strip_h;
        const int strip_gap = phone ? 8 : 12;
        const int cat_w = (cw - 3 * strip_gap) / 4;
        for (int g = 0; g < kSettingCategories; ++g) {
            const int rx = M + g * (cat_w + strip_gap);
            const bool selected = v.category == g;
            const bool focused = v.category_focus && selected;
            const bool hov = interactive && ui.hover(hit::kSettingCategoryBase + g, rx, strip_y, cat_w, strip_h);
            ui.rounded(rx, strip_y, cat_w, strip_h, kRadiusPill,
                       selected ? (focused || hov ? Color{40, 74, 48, 250} : Color{24, 42, 28, 225})
                                : (focused || hov ? kGlassButtonHover : kGlassButton));
            ui.rounded_outline(rx, strip_y, cat_w, strip_h, kRadiusPill, selected ? 2 : 1,
                               selected ? alpha(kBrandLime, 195) : kHairline);
            fit_text_raw(ui, setting_group_label(g), rx + cat_w / 2,
                         vcenter(ui, strip_y, strip_h, phone ? 20 : kTypeMeta, Weight::Bold),
                         phone ? 20 : kTypeMeta, 13, cat_w - 14,
                         selected ? kText : muted_color(ui), Weight::Bold, Align::Center);
            if (focused) ds::focus_ring(ui, rx, strip_y, cat_w, strip_h, kRadiusPill, 1.0f, kFocusRing);
        }

        const int list_top = sm.list_top;
        const int avail_h = sm.avail_h;
        const bool needs_scroll = sm.max_scroll_px > 0;
        int scroll_y = 0;
        if (needs_scroll) {
            scroll_y = (v.touch_scroll_active || v.scroll_px > 0)
                           ? std::clamp(v.scroll_px, 0, sm.max_scroll_px)
                           : sm.focus_centered_scroll_px;
        }

        const int clip_top = (scroll_y > 0) ? list_top : (list_top - 14);
        {
            ScopedClipRect clip(ui, M - 16, clip_top, cw + 32, std::max(0, bottom_lim - clip_top));
            for (const auto &item : lo.rows) {
                const int ry = list_top + item.y - scroll_y;
                if (ry + item.h <= clip_top || ry >= bottom_lim) continue;
                const SettingRow &row = rows[static_cast<size_t>(item.index)];
                const bool focused = !v.category_focus && v.focus == item.index;
                const bool editing_row = focused && v.editing && !row.action && !row.toggle;
                const bool hov = interactive &&
                                 hover_clipped(ui, hit::kSettingRowBase + item.index, M, ry, cw, item.h,
                                               list_top, bottom_lim);
                const bool danger = row.label == "Sign out";

                ui.rounded(M, ry, cw, item.h, 20, focused || hov ? kSurfaceRaised : kCard);
                ui.rounded_outline(M, ry, cw, item.h, 20, 1,
                                   editing_row ? alpha(kAccentHighlight, 160) : kHairline);

                const int control_w = item.toggle ? 84 : (item.slider ? 220 : 210);
                const int text_w = std::max(180, cw - 48 - control_w - 16);
                const int label_h = wrap_height(ui, item.label_lines, kTypeTitle, 4, Weight::Bold);
                const int text_y = row.help.empty() ? (ry + (item.h - label_h) / 2) : (ry + 18);
                draw_text_lines(ui, item.label_lines, M + 24, text_y, kTypeTitle, 4,
                                danger ? kDangerText : kText, Weight::Bold);
                if (!row.help.empty()) {
                    draw_wrapped(ui, T(row.help.c_str()), M + 24, text_y + label_h + 6, 19, text_w, 2,
                                 muted_color(ui), Weight::Regular, Align::Left, 2);
                }

                const int cy = ry + item.h / 2;
                if (item.toggle) {
                    draw_toggle(ui, right - 24 - kSettingsToggleW, cy - kSettingsToggleH / 2, row.value == "On");
                } else if (item.slider) {
                    const int count = std::max(2, row.value_count);
                    const int idx = std::clamp(row.value_index, 0, count - 1);
                    const float norm = static_cast<float>(idx) / static_cast<float>(count - 1);
                    draw_stepper_slider(ui, right - 24 - 220, cy - 18, 220, 36, norm, T(row.value.c_str()),
                                        focused, editing_row);
                } else {
                    const std::string val = row.value.empty() ? std::string(T("Open")) : std::string(T(row.value.c_str()));
                    const int pill_w = std::clamp(ui.measure_raw(val, kTypeCaption, Weight::Bold) + 34, 104, 210);
                    const int pill_x = right - 24 - pill_w;
                    const int pill_y = cy - 22;
                    ui.rounded(pill_x, pill_y, pill_w, 44, kRadiusPill,
                               editing_row || focused ? (danger ? kDanger : kAccentCta) : kGlassButton);
                    fit_text_raw(ui, val, pill_x + pill_w / 2, vcenter(ui, pill_y, 44, kTypeCaption, Weight::Bold),
                                 kTypeCaption, 13, pill_w - 18, kText, Weight::Bold, Align::Center);
                }
                if (focused) {
                    ds::focus_ring(ui, M, ry, cw, item.h, 20, 1.0f,
                                   editing_row ? kAccentHighlight : kFocusRing);
                }
            }
        }
        if (needs_scroll) {
            const int sx = std::min(W - safe.right - 8, right + 8);
            draw_slim_scrollbar(ui, sx, list_top, std::max(40, bottom_lim - list_top), avail_h,
                                sm.content_h, scroll_y);
        }
        return;
    }

    const bool is_phone_land = (mode == LayoutMode::PhoneLandscape);
    const bool show_help = lo.show_help;
    const int lw = lo.lw;

    // 1. Left navigation rail over cleared base surface.
    ui.fill(0, slide_y, lw, H, kSidebar);
    ui.fill(lw - 1, slide_y, 1, H, kHairline);

    const int title_top = slide_y + (is_phone_land ? 24 : 56);
    const int title_fs = is_phone_land ? 36 : kTypePageTitle;
    ui.text(T("Settings"), safe.left + (is_phone_land ? 28 : 44), title_top, title_fs, kText, Weight::Bold);

    const int cat_y0 = slide_y + (is_phone_land ? 92 : 152);
    const int cat_h = is_phone_land ? 56 : 64, cat_gap = is_phone_land ? 8 : 12;
    for (int g = 0; g < kSettingCategories; g++) {
        const int rx = safe.left + (is_phone_land ? 16 : 36);
        const int ry = cat_y0 + g * (cat_h + cat_gap);
        const int rw = lw - safe.left - (is_phone_land ? 32 : 72);
        const bool selected = v.category == g;
        const bool focused = v.category_focus && selected;
        const bool hov = interactive && ui.hover(hit::kSettingCategoryBase + g, rx, ry, rw, cat_h);
        if (focused) {
            ui.rounded(rx, ry, rw, cat_h, kRadiusIcon, kGlassButtonHover);
        } else if (selected) {
            ui.rounded(rx, ry, rw, cat_h, kRadiusIcon, Color{255, 255, 255, 20});
        } else if (hov) {
            ui.rounded(rx, ry, rw, cat_h, kRadiusIcon, Color{255, 255, 255, 10});
        }
        if (selected) {
            ui.rounded(rx + 4, ry + 14, 4, cat_h - 28, 2, kAccentHighlight);
        }
        const Color col = (focused || selected || hov) ? kText : muted_color(ui);
        ui.icon(setting_group_icon(g), rx + (is_phone_land ? 28 : 36), ry + cat_h / 2, is_phone_land ? 22 : 26, col);
        fit_text(ui, setting_group_label(g), rx + (is_phone_land ? 52 : 66),
                 vcenter(ui, ry, cat_h, is_phone_land ? kTypeMeta : kTypeBody,
                         selected ? Weight::Bold : Weight::Regular),
                 is_phone_land ? kTypeMeta : kTypeBody, 14, rw - (is_phone_land ? 64 : 82), col,
                 selected ? Weight::Bold : Weight::Regular);
        if (focused) ds::focus_ring(ui, rx, ry, rw, cat_h, kRadiusIcon, 1.0f, kFocusRing);
    }

    // 2. Right Detail Pane heading + Close X.
    const int right_pad = lo.right_pad;
    const int list_x = lo.list_x;
    const int hx = lo.hx;
    const int list_w = lo.list_w;
    const int close_s = is_phone_land ? 52 : 56;
    const int close_x = W - right_pad - close_s;
    const int close_y = slide_y + (is_phone_land ? 20 : 52);
    const bool hov_close = interactive && ui.hover(hit::kSettingClose, close_x, close_y, close_s, close_s);
    if (hov_close) ui.rounded(close_x, close_y, close_s, close_s, kRadiusPill, kGlassButtonHover);
    ui.icon(Icon::Close, close_x + close_s / 2, close_y + close_s / 2, 24, hov_close ? kText : kTextSoft);

    fit_text(ui, setting_group_label(v.category), list_x, title_top, title_fs, 26,
             close_x - list_x - 24, kText, Weight::Bold);

    // 3. Grouped XDS setting cards (continuous touch scroll on portable; focus-driven on TV).
    const int list_top = sm.list_top;
    const int bottom_lim = sm.bottom_lim;
    const int avail_h = sm.avail_h;
    const bool needs_scroll = sm.max_scroll_px > 0;
    int scroll_y = 0;
    if (needs_scroll) {
        scroll_y = (!is_tv && (v.touch_scroll_active || v.scroll_px > 0))
                       ? std::clamp(v.scroll_px, 0, sm.max_scroll_px)
                       : sm.focus_centered_scroll_px;
    }

    // Keep non-scrolling TV views unclipped so outer focus halos are untouched; enable clip +
    // scroll for all landscape modes whenever rows exceed avail_h.
    const int clip_top = (scroll_y > 0) ? list_top : (list_top - 16);
    {
        std::optional<ScopedClipRect> clip;
        if (needs_scroll) {
            clip.emplace(ui, list_x - 16, clip_top, list_w + 32, std::max(0, bottom_lim - clip_top));
        }
        for (const auto &item : lo.rows) {
            const int ry = list_top + item.y - scroll_y;
            if (needs_scroll && (ry + item.h <= clip_top || ry >= bottom_lim)) continue;
            const SettingRow &row = rows[static_cast<size_t>(item.index)];
            const bool focused = !v.category_focus && v.focus == item.index;
            const bool editing_row = focused && v.editing && !row.action && !row.toggle;
            const bool hov =
                interactive &&
                (needs_scroll
                     ? hover_clipped(ui, hit::kSettingRowBase + item.index, list_x, ry, list_w, item.h,
                                     list_top, bottom_lim)
                     : ui.hover(hit::kSettingRowBase + item.index, list_x, ry, list_w, item.h));
            const bool danger = row.label == "Sign out";

            ui.rounded(list_x, ry, list_w, item.h, 20, focused || hov ? kSurfaceRaised : kCard);
            ui.rounded_outline(list_x, ry, list_w, item.h, 20, 1,
                               editing_row ? alpha(kAccentHighlight, 160) : kHairline);

            const int label_h = wrap_height(ui, item.label_lines, kTypeTitle, 4, Weight::Bold);
            draw_text_lines(ui, item.label_lines, list_x + 28, ry + (item.h - label_h) / 2, kTypeTitle, 4,
                            danger ? kDangerText : kText, Weight::Bold);

            const int cy = ry + item.h / 2;
            if (item.toggle) {
                draw_toggle(ui, list_x + list_w - 88, cy - kSettingsToggleH / 2, row.value == "On");
            } else if (item.slider) {
                const int count = std::max(2, row.value_count);
                const int idx = std::clamp(row.value_index, 0, count - 1);
                const float norm = static_cast<float>(idx) / static_cast<float>(count - 1);
                draw_stepper_slider(ui, list_x + list_w - 328, cy - 18, 300, 36, norm, T(row.value.c_str()),
                                    focused, editing_row);
            } else {
                const std::string val = row.value.empty() ? std::string(T("Open")) : std::string(T(row.value.c_str()));
                const int arrow_room = editing_row ? 44 : 0;
                const int cw = std::clamp(ui.measure_raw(val, kTypeCaption, Weight::Bold) + 40 + arrow_room,
                                          116 + arrow_room, 260);
                const int chip_x = list_x + list_w - 28 - cw;
                const int chip_y = cy - 22;
                const Color chip_bg =
                    editing_row ? kAccentCta
                                : (focused ? (danger ? kDanger : kAccentCta)
                                           : (hov ? kGlassButtonHover : kGlassButton));
                ui.rounded(chip_x, chip_y, cw, 44, kRadiusPill, chip_bg);
                if (editing_row) {
                    ui.rounded_outline(chip_x, chip_y, cw, 44, kRadiusPill, 2, kAccentHighlight);
                    ui.icon(Icon::ChevronLeft, chip_x + 18, cy, 18, kText);
                    ui.icon(Icon::ChevronRight, chip_x + cw - 18, cy, 18, kText);
                }
                fit_text_raw(ui, val, chip_x + cw / 2, vcenter(ui, chip_y, 44, kTypeCaption, Weight::Bold),
                             kTypeCaption, 14, cw - 20 - arrow_room, kText, Weight::Bold, Align::Center);
            }

            if (focused) {
                ds::focus_ring(ui, list_x, ry, list_w, item.h, 20, 1.0f,
                               editing_row ? kAccentHighlight : kFocusRing);
            }
        }
    }
    if (needs_scroll) {
        const int sx = std::min(W - safe.right - 8, list_x + list_w + 10);
        draw_slim_scrollbar(ui, sx, list_top, std::max(40, bottom_lim - list_top), avail_h,
                            sm.content_h, scroll_y);
    }

    // 4. Right-side contextual Help Card (exact [1444,156,424,384] at W=1920), hidden on narrow tablets.
    const int sel = std::clamp(v.focus, 0, std::max(0, static_cast<int>(rows.size()) - 1));
    if (show_help && !rows.empty()) {
        const int hy = slide_y + 156, hw = W - right_pad - hx, hh = 384;
        ui.rounded(hx, hy, hw, hh, 24, kSidebar);
        ui.rounded_outline(hx, hy, hw, hh, 24, 1, kHairline);
        ui.icon(Icon::Info, hx + 38, hy + 42, 26, kAccentHighlight);
        fit_text(ui, T(rows[static_cast<size_t>(sel)].label.c_str()), hx + 62, hy + 28, kTypeBody, 16,
                 hw - 86, kText, Weight::Bold);
        const int help_line_gap = 8;
        const int help_avail_h = hh - 82 - 24;
        const int help_max_lines = max_wrapped_lines_for_height(
            help_avail_h, ui.line_height(kTypeBody, Weight::Regular), help_line_gap);
        draw_wrapped(ui, T(rows[static_cast<size_t>(sel)].help.c_str()), hx + 28, hy + 82, kTypeBody,
                     hw - 56, help_line_gap, muted_color(ui), Weight::Regular, Align::Left, help_max_lines);
    }
}

namespace update_dialog {
bool two_buttons(int kind) {
    return kind == kAvailable || kind == kNetworkError || kind == kServerError;
}

const char *primary_action_label(int kind, bool supports_store_update) {
    switch (kind) {
        case kAvailable: return supports_store_update ? "Open Homebrew Channel" : "Open releases";
        case kNetworkError:
        case kServerError: return "Try again";
        default: return "Close";
    }
}
}  // namespace update_dialog

ModalDialogSpec update_dialog_spec(const SettingsState &v) {
    ModalDialogSpec spec;
    const std::string version =
        v.update_latest_version.empty() ? std::string(app_version()) : v.update_latest_version;
    spec.primary = T(update_dialog::primary_action_label(v.update_dialog, v.supports_store_update));
    if (update_dialog::two_buttons(v.update_dialog)) spec.secondary = T("Close");
    switch (v.update_dialog) {
        case update_dialog::kChecking:
            spec.title = T("Checking for updates");
            spec.body = T("Checking the latest published release.");
            spec.icon = Icon::Info;
            spec.icon_color = kAccentHighlight;
            spec.spinner = true;
            break;
        case update_dialog::kUpToDate:
            spec.title = T("Up to date");
            spec.body = i18n::tr_format("You have the latest version, {version}.", version);
            spec.icon = Icon::Check;
            spec.icon_color = kAccentHighlight;
            break;
        case update_dialog::kAvailable:
            spec.title = T("Update available");
            spec.body = i18n::tr_format("Update {version} available", version);
            spec.icon = Icon::Info;
            spec.icon_color = kAccentHighlight;
            if (!v.update_release_notes.empty()) {
                spec.details_title = T("What's new");
                spec.details = v.update_release_notes;
            }
            if (application::is_release_page_url(v.update_dialog_url)) spec.qr_url = v.update_dialog_url;
            spec.qr_note = T(v.supports_store_update
                                 ? "Scan the QR code or open Homebrew Channel to update."
                                 : "Scan the QR code or install the new .wgt from your PC.");
            break;
        case update_dialog::kNetworkError:
            spec.title = T("Couldn\xE2\x80\x99t check for updates");
            spec.body = T("Check your internet connection and try again.");
            spec.icon = Icon::Warning;
            spec.icon_color = kWarning;
            break;
        case update_dialog::kServerError:
            spec.title = T("Couldn\xE2\x80\x99t check for updates");
            spec.body = T("The update server returned an unexpected response. Try again later.");
            spec.icon = Icon::Warning;
            spec.icon_color = kWarning;
            break;
        case update_dialog::kBrowserError:
            spec.title = T("Couldn\xE2\x80\x99t open the browser");
            spec.body = T("Update through Homebrew Channel on your TV instead.");
            spec.icon = Icon::Warning;
            spec.icon_color = kWarning;
            if (application::is_release_page_url(v.update_dialog_url)) spec.qr_url = v.update_dialog_url;
            spec.qr_note = T(v.supports_store_update
                                 ? "Scan the QR code or open Homebrew Channel to update."
                                 : "Scan the QR code or install the new .wgt from your PC.");
            break;
        default: break;
    }
    return spec;
}

const char *rollback_instruction_key(std::string_view platform_id) {
    if (platform_id == "android") {
        return "Uninstall OpenXCloud first (Android blocks downgrades), then install an older APK from Releases.";
    }
    if (platform_id == "webos") {
        return "Install an older IPK from Releases via Homebrew Channel or webOS Dev Manager.";
    }
    if (platform_id == "tizen") {
        return "Sideload an older WGT package from Releases.";
    }
    return "Download an older package from Releases and follow your platform's install steps.";
}

ModalDialogSpec rollback_dialog_spec(const SettingsState &v) {
    ModalDialogSpec spec;
    const std::string raw_ver = v.rollback_version.empty() ? std::string(app_version()) : v.rollback_version;
    const std::string display_ver = (!raw_ver.empty() && raw_ver[0] != 'v' && raw_ver[0] != 'V' &&
                                     raw_ver != "dev")
                                        ? ("v" + raw_ver)
                                        : raw_ver;
    spec.title = T("Previous versions");
    spec.body = i18n::tr_format("Current version: {version}", display_ver);
    spec.icon = v.rollback_browser_error ? Icon::Warning : Icon::Reset;
    spec.icon_color = v.rollback_browser_error ? kWarning : kAccentHighlight;
    if (application::is_releases_list_url(application::kReleasesListUrl)) {
        spec.qr_url = application::kReleasesListUrl;
    }
    spec.qr_note = v.rollback_browser_error
                       ? std::string(T("Couldn't open browser. Scan the QR code instead."))
                       : std::string(T(rollback_instruction_key(v.rollback_platform)));
    if (v.supports_browser_open) {
        spec.primary = T("Open Releases");
        spec.secondary = T("Close");
    } else {
        spec.primary = T("Close");
    }
    return spec;
}

void settings(Ui &ui, const std::vector<SettingRow> &rows, const SettingsState &v, const Home *backdrop,
              const Shell *backdrop_shell, double t, MotionState *motion) {
    (void)backdrop;
    (void)backdrop_shell;
    const bool confirm = v.confirm_action != 0;
    const bool update_modal = v.update_dialog != update_dialog::kNone;
    const bool rollback_modal = v.rollback_dialog;
    const bool diag_modal = v.diagnostics_dialog;
    const bool modal = confirm || update_modal || rollback_modal || diag_modal;
    const float op = (motion && !modal) ? motion->overlay_progress(t) : 1.0f;

    ui.set_hover_enabled(!modal);
    settings_window(ui, rows, v, !modal, op);

    if (confirm) {
        ui.set_hover_enabled(true);
        const bool signout = v.confirm_action == 1;
        if (signout)
            draw_confirm_modal(ui, "Sign out?", "This TV will forget your account.", "Sign out",
                               v.dialog_focus, Icon::SignOut, true);
        else
            draw_confirm_modal(ui, "Restore defaults?",
                               "Resets video, audio, controller, and UI settings to defaults. Your Xbox sign-in stays intact.",
                               "Reset", v.dialog_focus, Icon::Reset, false);
    } else if (update_modal) {
        ui.set_hover_enabled(true);
        ModalDialogSpec spec = update_dialog_spec(v);
        const int focus = update_dialog::two_buttons(v.update_dialog) ? (v.update_dialog_focus == 1 ? 1 : 0) : 0;
        draw_modal_dialog(ui, spec, focus, t);
    } else if (rollback_modal) {
        ui.set_hover_enabled(true);
        ModalDialogSpec spec = rollback_dialog_spec(v);
        const int focus = v.supports_browser_open ? (v.rollback_dialog_focus == 1 ? 1 : 0) : 0;
        draw_modal_dialog(ui, spec, focus, t);
    } else if (diag_modal) {
        ui.set_hover_enabled(true);
        ModalDialogSpec spec;
        spec.title = T("Diagnostics");
        spec.primary = T("Close");
        spec.icon = Icon::Info;
        spec.icon_color = kAccentHighlight;
        spec.footer_note = T("No personal or account data is shown.");
        size_t pos = 0;
        while (pos <= v.diagnostics_text.size() && spec.body_lines.size() < 12) {
            const size_t nl = v.diagnostics_text.find('\n', pos);
            const std::string line = nl == std::string::npos ? v.diagnostics_text.substr(pos)
                                                             : v.diagnostics_text.substr(pos, nl - pos);
            if (!line.empty()) spec.body_lines.push_back(line);
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        draw_modal_dialog(ui, spec, 0, t);
    }
}

}  // namespace xs::screens
