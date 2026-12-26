// screens_settings
#include "adapters/ui/sdl/screens_internal.hpp"
#include "adapters/ui/sdl/design_system.hpp"
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>
#include "adapters/ui/sdl/i18n.hpp"
#include "core/application/update_check.hpp"

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// Settings: floating rounded window over dimmed Home
// ---------------------------------------------------------------------------------------------
const char *setting_group_label(int group) {
    static const char *const names[] = {"Audio & video", "Streaming", "Input", "Account"};
    return T(names[std::clamp(group, 0, 3)]);
}


void draw_toggle(Ui &ui, int x, int y, bool on) {
    const int sw = kSettingsToggleW, sh = kSettingsToggleH;
    ui.rounded(x, y, sw, sh, sh / 2, on ? kAccentCta : kGlassButton);
    const int knob = sh - 6;
    const int margin = 3;
    const int kx = on ? x + sw - knob - margin : x + margin;
    ui.rounded(kx, y + margin, knob, knob, knob / 2, kText);
}

struct SettingRowLayout {
    int index = -1;
    int y = 0;
    int h = 0;
    bool toggle = false;
    bool slider = false;
    SettingsRowColumns cols;
    WrappedLines label_lines;
    WrappedLines value_lines;
};

void settings_window(Ui &ui, const std::vector<SettingRow> &rows, const SettingsState &v, bool interactive,
                     float progress = 1.0f) {
    const int W = ui.width(), H = ui.height();
    const int w = kSettingsW, h = kSettingsH;
    int x = (W - w) / 2;
    int y = (H - h) / 2;
    // With a live PiP window, center the Settings window in the space left of the dock so
    // neither the panel nor its help copy sits under the floating video.
    if (v.pip) {
        const int clear_left = pip_left(W);
        if (clear_left > w) x = (clear_left - w) / 2;
    }
    // When a toast is visible, lift the window clear of the stacked toast above the footer hints.
    if (v.toast_height > 0) {
        const int toast_bottom = H - kHintBottom - kHintKeyH - kToastBottomGap;
        const int toast_top = toast_bottom - v.toast_height;
        const int limit_y = toast_top - kSpace3 - h;
        y = std::max(scaled(12), std::min(y, limit_y));
    }
    const float p = motion::clamp01(progress);
    y += static_cast<int>(std::lround((1.0f - p) * static_cast<float>(scaled(28))));
    const int lw = kSettingsLeftW;
    const int pad = kSettingsPad;
    ds::sheet_panel(ui, x, y, w, h, kRadiusPanel, kOverlay, 170);

    // Left sidebar clipped neatly inside the outer 1px hairline.
    ui.rounded(x, y, lw, h, kRadiusPanel, kSidebar);
    ui.fill(x + lw - kRadiusPanel, y, kRadiusPanel, h, kSidebar);

    // Left: heading + categories. Full labels wrap onto a second line instead of truncating.
    const int heading_y = y + scaled(26);
    ui.text(T("Settings"), x + pad, heading_y, kTypePanel, kText, Weight::Bold);
    const int cat_inset = scaled(16);
    const int cat_y = y + scaled(84);
    const int cat_row_h = scaled(46), cat_gap = scaled(4);
    const int cat_text_pad = scaled(14);
    const int cat_lines_gap = scaled(3);
    for (int g = 0; g < kSettingCategories; g++) {
        const int ry = cat_y + g * (cat_row_h + cat_gap);
        const int rx = x + cat_inset, rw = lw - 2 * cat_inset;
        const bool selected = v.category == g;
        const bool focused = v.category_focus && selected;
        const bool hov = interactive && ui.hover(hit::kSettingCategoryBase + g, rx, ry, rw, cat_row_h);
        if (focused) {
            ui.rounded(rx, ry, rw, cat_row_h, kRadiusMd, Color{255, 255, 255, 18});
            ds::focus_ring(ui, rx, ry, rw, cat_row_h, kRadiusMd, 1.0f, kFocusRing);
        } else if (selected) {
            ui.rounded(rx, ry, rw, cat_row_h, kRadiusMd, Color{255, 255, 255, 18});
        } else if (hov) {
            ui.rounded(rx, ry, rw, cat_row_h, kRadiusMd, Color{255, 255, 255, 10});
        }
        const Color tc = (focused || selected || hov) ? kText : kTextSoft;
        const Weight cat_weight = selected ? Weight::Bold : Weight::Regular;
        const auto cat_lines =
            wrap_lines(ui, setting_group_label(g), kTypeCard, rw - 2 * cat_text_pad, cat_weight);
        const int cat_h = wrap_height(ui, cat_lines, kTypeCard, cat_lines_gap, cat_weight);
        draw_text_lines(ui, cat_lines, rx + cat_text_pad, ry + (cat_row_h - cat_h) / 2, kTypeCard, cat_lines_gap,
                        tc, cat_weight);
    }

    // Right pane heading + close pill.
    const int rx0 = x + lw;
    const int rw = w - lw;
    const int close_s = scaled(46), close_x = x + w - pad - close_s, close_y = y + scaled(18);
    const bool hov_close = interactive && ui.hover(hit::kSettingClose, close_x, close_y, close_s, close_s);
    ui.rounded(close_x, close_y, close_s, close_s, kRadiusMd, hov_close ? kButtonHover : kButton);
    ui.icon(Icon::Close, close_x + close_s / 2, close_y + close_s / 2, scaled(17), kText);

    const int list_x = rx0 + pad, list_w = rw - 2 * pad;
    const int heading_max = list_w - close_s - scaled(16);
    const auto heading_lines =
        wrap_lines(ui, setting_group_label(v.category), kTypePanel, heading_max, Weight::Bold);
    const int heading_gap = scaled(3);
    draw_text_lines(ui, heading_lines, rx0 + pad, heading_y, kTypePanel, heading_gap, kText, Weight::Bold);

    // Rows for the active category use fixed shared columns: every slider track shares one x and
    // width, every readout right-aligns in the fixed value column, and labels wrap inside the
    // remaining label column. Row heights grow for wrapped text instead of truncating or shrinking.
    const int lx0 = list_x + kSettingsRowPadX, lx1 = list_x + list_w - kSettingsRowPadX;
    const int list_y = y + scaled(96);
    const int row_gap = kSettingRowGap;
    const int label_fs = kTypeCard;
    const int value_fs = kTypeValue;
    const int lines_gap = kSettingsLineGap;

    std::vector<SettingRowLayout> layout;
    layout.reserve(rows.size());
    int row_y = list_y;
    for (int i = 0; i < static_cast<int>(rows.size()); i++) {
        const SettingRow &row = rows[static_cast<size_t>(i)];
        if (row.group != v.category) continue;
        const bool focused = !v.category_focus && v.focus == i;
        const Weight label_weight = focused ? Weight::Bold : Weight::Regular;
        const bool toggle = row.toggle;
        const bool slider = !row.action && !toggle && row.value_index >= 0 && row.value_count > 1;
        const std::string label = T(row.label.c_str());
        const std::string value = T(row.value.c_str());

        SettingRowLayout item;
        item.index = i;
        item.toggle = toggle;
        item.slider = slider;
        item.cols = settings_row_columns(lx0, lx1, toggle, slider);
        item.label_lines = wrap_lines(ui, label, label_fs, item.cols.label_w, label_weight);
        item.value_lines = wrap_lines(ui, value, value_fs, item.cols.value_w, Weight::Regular);
        const int label_h = wrap_height(ui, item.label_lines, label_fs, lines_gap, label_weight);
        const int value_h = wrap_height(ui, item.value_lines, value_fs, lines_gap, Weight::Regular);
        const int control_h = toggle ? kSettingsToggleH
                                     : (slider ? std::max(kSettingsSliderH, kSettingsSliderThumb)
                                               : kSettingsActionIcon);
        const int content_h = std::max(label_h, std::max(value_h, control_h));
        item.h = std::max(kSettingsRowH, content_h + 2 * kSettingsRowPadY);
        item.y = row_y;
        row_y += item.h + row_gap;
        layout.push_back(std::move(item));
    }

    for (const auto &item : layout) {
        const SettingRow &row = rows[static_cast<size_t>(item.index)];
        const bool focused = !v.category_focus && v.focus == item.index;
        const bool hov = interactive && ui.hover(hit::kSettingRowBase + item.index, list_x, item.y, list_w, item.h);
        if (focused || hov) {
            ui.rounded(list_x, item.y, list_w, item.h, kRadiusMd,
                       focused ? kGlassButtonFocus : kGlassButtonHover);
            if (focused) {
                ds::focus_ring(ui, list_x, item.y, list_w, item.h, kRadiusMd, 1.0f, kFocusRing);
            } else {
                ui.rounded_outline(list_x - 1, item.y - 1, list_w + 2, item.h + 2, kRadiusMd + 1, 1,
                                   Color{255, 255, 255, 90});
            }
        }
        const bool danger = row.label == "Sign out";
        const Weight label_weight = focused ? Weight::Bold : Weight::Regular;
        const Color label_color = focused || hov ? (danger ? kDangerText : kText) : kTextSoft;
        const int label_h = wrap_height(ui, item.label_lines, label_fs, lines_gap, label_weight);
        draw_text_lines(ui, item.label_lines, item.cols.label_x, item.y + (item.h - label_h) / 2, label_fs,
                        lines_gap, label_color, label_weight);
        const int value_h = wrap_height(ui, item.value_lines, value_fs, lines_gap, Weight::Regular);
        const int value_y = item.y + (item.h - value_h) / 2;
        const Color value_color =
            item.toggle ? (focused || hov ? kTextSoft : muted_color(ui))
                        : (item.slider ? (focused || hov ? kText : kTextSoft)
                                       : (focused || hov ? (danger ? kDangerText : kText) : muted_color(ui)));
        draw_text_lines(ui, item.value_lines, item.cols.value_right, value_y, value_fs, lines_gap, value_color,
                        Weight::Regular, Align::Right);
        const int cy = item.y + item.h / 2;
        if (item.toggle) {
            draw_toggle(ui, item.cols.control_x, cy - kSettingsToggleH / 2, row.value == "On");
        } else if (item.slider) {
            const int th = kSettingsSliderH;
            const int tx = item.cols.control_x, ty = cy - th / 2;
            ui.rounded(tx, ty, item.cols.control_w, th, th / 2, kButton);
            const int count = std::max(2, row.value_count);
            const int idx = std::clamp(row.value_index, 0, count - 1);
            const int fw = std::max(th, item.cols.control_w * idx / (count - 1));
            ui.rounded(tx, ty, fw, th, th / 2, kAccentCta);
            const int thumb = kSettingsSliderThumb;
            ui.rounded(tx + fw - thumb / 2, cy - thumb / 2, thumb, thumb, thumb / 2, kText);
        } else {
            const int icon_x = item.cols.control_x + item.cols.control_w / 2;
            ui.icon(Icon::ChevronRight, icon_x, cy, kSettingsActionIcon, focused || hov ? kText : kTextDim);
        }
    }

    // Open contextual help under a single hairline at the bottom of the right pane.
    const int sel = std::clamp(v.focus, 0, std::max(0, static_cast<int>(rows.size()) - 1));
    if (!rows.empty()) {
        const int help_pad = scaled(20), help_gap = scaled(5), help_gap_top = scaled(18);
        const auto help_lines = wrap_lines(ui, T(rows[static_cast<size_t>(sel)].help.c_str()), kTypeSmall,
                                           list_w - 2 * help_pad, Weight::Regular);
        if (help_lines && !help_lines->empty()) {
            const int help_h = wrap_height(ui, help_lines, kTypeSmall, help_gap, Weight::Regular);
            const int hy = y + h - scaled(22) - help_h;
            ui.fill(list_x, hy - help_gap_top, list_w, 1, border_color(ui));
            draw_text_lines(ui, help_lines, list_x + help_pad, hy, kTypeSmall, help_gap, muted_color(ui),
                            Weight::Regular);
        }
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
            spec.icon_color = kAccent;
            spec.spinner = true;
            break;
        case update_dialog::kUpToDate:
            spec.title = T("Up to date");
            spec.body = i18n::tr_format("You have the latest version, {version}.", version);
            spec.icon = Icon::Check;
            spec.icon_color = kAccent;
            break;
        case update_dialog::kAvailable:
            spec.title = T("Update available");
            spec.body = i18n::tr_format("Update {version} available", version);
            spec.icon = Icon::Info;
            spec.icon_color = kAccent;
            if (application::is_release_page_url(v.update_dialog_url))
                spec.qr_url = v.update_dialog_url;
            spec.qr_note = T(v.supports_store_update
                                 ? "Scan the QR code or open Homebrew Channel to update."
                                 : "Scan the QR code or install the new .wgt from your PC.");
            break;
        case update_dialog::kNetworkError:
            spec.title = T("Couldn’t check for updates");
            spec.body = T("Check your internet connection and try again.");
            spec.icon = Icon::Warning;
            spec.icon_color = kWarning;
            break;
        case update_dialog::kServerError:
            spec.title = T("Couldn’t check for updates");
            spec.body = T("The update server returned an unexpected response. Try again later.");
            spec.icon = Icon::Warning;
            spec.icon_color = kWarning;
            break;
        case update_dialog::kBrowserError:
            spec.title = T("Couldn’t open the browser");
            spec.body = T("Update through Homebrew Channel on your TV instead.");
            spec.icon = Icon::Warning;
            spec.icon_color = kWarning;
            if (application::is_release_page_url(v.update_dialog_url))
                spec.qr_url = v.update_dialog_url;
            spec.qr_note = T(v.supports_store_update
                                 ? "Scan the QR code or open Homebrew Channel to update."
                                 : "Scan the QR code or install the new .wgt from your PC.");
            break;
        default:
            break;
    }
    return spec;
}

void settings(Ui &ui, const std::vector<SettingRow> &rows, const SettingsState &v, const Home *backdrop,
              const Shell *backdrop_shell, double t, MotionState *motion) {
    const bool confirm = v.confirm_action != 0;
    const bool update_modal = v.update_dialog != update_dialog::kNone;
    const bool modal = confirm || update_modal;

    // Dimmed Home behind the floating window.
    ui.set_hover_enabled(false);
    if (backdrop && backdrop_shell) {
        Shell plain = *backdrop_shell;
        plain.overlay = Overlay::None;
        plain.confirm = kConfirmNone;
        plain.header_focused = false;
        const uint64_t key = home_backdrop_key(ui, *backdrop, plain);
        const bool hero_crossfading = backdrop->prev_hero_art && backdrop->hero_blend < 0.999f;
        bool drawn = !hero_crossfading && ui.draw_cached_layer(key);
        if (!drawn) {
            if (!hero_crossfading && ui.begin_cached_layer(key)) {
                home_contents(ui, *backdrop, plain, false, nullptr, 0.0);
                ui.end_cached_layer();
                drawn = ui.draw_cached_layer(key);
            }
            if (!drawn) home_contents(ui, *backdrop, plain, false, nullptr, 0.0);
        }
    } else {
        stage_bg(ui);
    }
    const float op = (motion && !modal) ? motion->overlay_progress(t) : 1.0f;
    ds::sheet_scrim(ui, op, 150);

    ui.set_hover_enabled(!modal);
    settings_window(ui, rows, v, !modal, op);

    if (confirm) {
        ui.set_hover_enabled(true);
        const bool signout = v.confirm_action == 1;
        if (signout)
            draw_confirm_modal(ui, "Sign out?", "This TV will forget your account.", "Sign out", v.dialog_focus,
                               Icon::SignOut, true);
        else
            draw_confirm_modal(ui, "Restore defaults?",
                               "Reset all settings to their recommended values.", "Reset", v.dialog_focus,
                               Icon::Reset, false);
    } else if (update_modal) {
        ui.set_hover_enabled(true);
        ModalDialogSpec spec = update_dialog_spec(v);
        const int focus = update_dialog::two_buttons(v.update_dialog) ? (v.update_dialog_focus == 1 ? 1 : 0) : 0;
        draw_modal_dialog(ui, spec, focus, t);
    }

    Hint hints[5];
    int hn = 0;
    const char *ok = v.hint_pad ? "A" : "OK";
    const char *back = v.hint_pad ? "B" : "BACK";
    const char *tab_key = v.hint_pad ? "LB / RB" : "CH+ / CH-";
    if (confirm) {
        hints[hn++] = {"LEFT / RIGHT", "Choose"};
        hints[hn++] = {ok, "Confirm"};
        hints[hn++] = {back, "Cancel"};
    } else if (update_modal) {
        if (update_dialog::two_buttons(v.update_dialog)) {
            hints[hn++] = {"LEFT / RIGHT", "Choose"};
            hints[hn++] = {ok, "Confirm"};
            hints[hn++] = {back, "Close"};
        } else {
            hints[hn++] = {ok, "Close"};
            hints[hn++] = {back, "Back"};
        }
    } else if (v.category_focus) {
        hints[hn++] = {"UP / DOWN", "Category"};
        hints[hn++] = {ok, "Open"};
        hints[hn++] = {back, "Back"};
    } else {
        hints[hn++] = {ok, "Select"};
        hints[hn++] = {"LEFT / RIGHT", "Change"};
        hints[hn++] = {"UP / DOWN", "Move"};
        hints[hn++] = {tab_key, "Category"};
        hints[hn++] = {back, "Back"};
    }
    footer_hints(ui, hints, hn, false);
}

}  // namespace xs::screens
