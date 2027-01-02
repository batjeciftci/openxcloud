// XDS Overlays: Controller Preflight ("Let's get ready"), In-Stream Guide (Cloud & Remote Play,
// zero telemetry rows), minimal top-left Stream Guide pill, Idle Warning, Controller Disconnected,
// PiP dock, and floating Toast stack.
#include "screens_internal.hpp"
#include "design_system.hpp"
#include "i18n.hpp"
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>
#include "application/settings.hpp"
#include "application/stream_menu.hpp"
#include "application/text_wrap.hpp"
#include "application/toast.hpp"

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

namespace {

void draw_modal_cta(Ui &ui, int x, int y, int w, int h, int hit_id, const std::string &label, bool primary,
                    bool focused) {
    const bool hov = ui.hover(hit_id, x, y, w, h);
    const bool show_foc = ds::show_focus_ring(ui, focused);
    const Color bg = primary ? (show_foc || hov ? kAccentCtaHover : kAccentCta)
                             : (show_foc || hov ? kGlassButtonHover : kGlassButton);
    ui.rounded(x, y, w, h, kRadiusIcon, bg);
    if (!primary) {
        ui.rounded_outline(x, y, w, h, kRadiusIcon, 1, Color{107, 117, 132, 64});
    }
    fit_text_raw(ui, label, x + w / 2, vcenter(ui, y, h, kTypeTitle, Weight::Bold), kTypeTitle, 18, w - 32,
                 kText, Weight::Bold, Align::Center);
    if (show_foc) ds::focus_ring(ui, x, y, w, h, kRadiusIcon, 1.0f, kFocusRing);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Streaming overlays
// ---------------------------------------------------------------------------------------------
void idle_warning(Ui &ui, int seconds) {
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    ui.clear({0, 0, 0, 0});
    ds::sheet_scrim(ui, 1.0f, 160);

    const int w = std::min(780, std::max(320, W - safe.left - safe.right - 64));
    const int h = std::min(360, std::max(280, H - safe.top - safe.bottom - 64));
    const int x = safe.left + (W - safe.left - safe.right - w) / 2;
    const int y = safe.top + (H - safe.top - safe.bottom - h) / 2;
    ds::sheet_panel(ui, x, y, w, h, kRadiusDialog, kOverlay, 200, kGlassBorderBright);

    ui.icon(Icon::Warning, x + 68, y + 66, 38, kWarning);
    fit_text(ui, T("Still playing?"), x + 104, y + 46, kTypeSection, 24, w - 260, kText, Weight::Bold,
             Align::Left);

    const int secs = std::max(0, seconds);
    char time_buf[32];
    snprintf(time_buf, sizeof time_buf, "%d:%02d", secs / 60, secs % 60);
    const Color tc = seconds <= 15 ? kDangerText : kWarning;
    ui.text_raw(time_buf, x + w - 48, y + 44, 38, tc, Weight::Bold, Align::Right);

    draw_wrapped(ui, T("Press any button to keep playing"), x + 48, y + 128, kTypeTitle, w - 96, 6,
                 muted_color(ui), Weight::Regular, Align::Left, 3);

    const float pct = std::clamp(static_cast<float>(secs) / 120.0f, 0.0f, 1.0f);
    ui.progress_bar(x + 48, y + h - 72, w - 96, 12, pct, Color{255, 255, 255, 32}, tc);
}

void controller_preflight_modal(Ui &ui, int focus, bool hint_pad) {
    // Exact 1:1 XDS "Let's get ready" sheet: [570, 170, 780, 740] (r=32, #1B1D20FA),
    // focusable Fluent Close X [1278, 202, 48, 48], circular controller medallion,
    // amber #FFB900 status bar [618, 608, 683, 68], and bottom-docked 683x63 CTAs.
    (void)hint_pad;
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const int w = std::min(780, std::max(320, W - safe.left - safe.right - 32));
    const int h = std::min(740, std::max(420, H - safe.top - safe.bottom - 32));
    const int x = safe.left + (W - safe.left - safe.right - w) / 2;  // 570
    const int y = safe.top + (H - safe.top - safe.bottom - h) / 2;   // 170
    const int pad_x = (w < 640) ? 28 : 48;
    const int ix = x + pad_x;                                        // 618 at w=780
    const int inner_w = w - 2 * pad_x - ((w == 780) ? 1 : 0);        // 683 at w=780
    const bool compact_h = h < 720;

    ds::sheet_scrim(ui, 1.0f, 204);
    ds::sheet_panel(ui, x, y, w, h, kRadiusDialog, kOverlay, 200, kGlassBorderBright);

    // Header "Let's get ready" + focusable Fluent Close X.
    const int hdr_y = y + (compact_h ? 24 : 38);
    fit_text(ui, T("Let's get ready"), ix, hdr_y, kTypeSection, 22, inner_w - 64, kText, Weight::Bold);
    const int close_s = 48;
    const int close_x = x + w - 24 - close_s;  // 1278
    const int close_y = y + (compact_h ? 20 : 32);
    const bool f_close = ds::show_focus_ring(ui, focus == 2);
    const bool hov_close = ui.hover(hit::kPreflightClose, close_x, close_y, close_s, close_s);
    if (f_close || hov_close) {
        ui.rounded(close_x, close_y, close_s, close_s, kRadiusPill, kGlassButton);
    }
    ui.icon(Icon::Close, close_x + close_s / 2, close_y + close_s / 2, 24, kText);
    if (f_close) ds::focus_ring(ui, close_x, close_y, close_s, close_s, kRadiusPill, 1.0f, kFocusRing);

    // Subtitle "You'll need a controller to play".
    const int sub_y = y + (compact_h ? 68 : 92);
    fit_text(ui, T("You'll need a controller to play"), ix, sub_y, kTypeTitle, 18, inner_w,
             muted_color(ui), Weight::Regular);

    // Bottom-docked CTAs: focus 0 = Continue anyway (#008746), focus 1 = Cancel (glass).
    const int btn_h = (ui.layout_mode() == LayoutMode::PhonePortrait) ? 72 : 63;
    const int btn_gap = compact_h ? 10 : 16;
    const int by2 = compact_h ? (y + h - 24 - btn_h) : (y + 617);
    const int by1 = compact_h ? (by2 - btn_gap - btn_h) : (y + 538);

    // Status bar with amber #FFB900 warning icon and border.
    const int bar_h = compact_h ? 58 : 68;
    const int bar_y = compact_h ? (by1 - 16 - bar_h) : (y + 438);
    ui.rounded(ix, bar_y, inner_w, bar_h, kRadiusCard, kSurfaceRaised);
    ui.rounded_outline(ix, bar_y, inner_w, bar_h, kRadiusCard, 1, alpha(kWarning, 105));
    ui.icon(Icon::Warning, ix + (compact_h ? 34 : 36), bar_y + bar_h / 2, compact_h ? 26 : 32, kWarning);
    fit_text(ui, T("Controller not detected"), ix + (compact_h ? 64 : 68),
             vcenter(ui, bar_y, bar_h, kTypeTitle, Weight::Bold),
             kTypeTitle, 18, inner_w - (compact_h ? 80 : 84), kText, Weight::Bold);

    // Centered circular medallion scaled smoothly to available space between subtitle and status bar.
    const int med_top = sub_y + ui.line_height(kTypeTitle, Weight::Regular) + 12;
    const int med_avail = std::max(80, bar_y - 16 - med_top);
    const int med_s = compact_h ? std::min(156, med_avail) : 176;
    const int med_x = x + (w - med_s) / 2;
    const int med_y = compact_h ? (med_top + (med_avail - med_s) / 2) : (y + 196);
    ui.radial_wash(x + w / 2 - 210, med_y - 24, 420, med_s + 48, 0.50f, 0.50f, 0.45f, 0.48f,
                   Color{94, 104, 118, 76});
    ui.rounded(med_x, med_y, med_s, med_s, med_s / 2, kSurfaceRaised);
    ui.rounded_outline(med_x, med_y, med_s, med_s, med_s / 2, 1, kGlassBorderBright);
    ui.icon(Icon::ControllerDisconnected, med_x + med_s / 2, med_y + med_s / 2, med_s * 59 / 100, kText);

    draw_modal_cta(ui, ix, by1, inner_w, btn_h, hit::kPreflightContinue, T("Continue anyway"), true,
                   focus == 0);
    draw_modal_cta(ui, ix, by2, inner_w, btn_h, hit::kPreflightConnect, T("Cancel"), false, focus == 1);
}

void controller_disconnected_overlay(Ui &ui, bool hint_pad) {
    (void)hint_pad;
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    ui.clear({0, 0, 0, 0});
    ds::sheet_scrim(ui, 1.0f, 196);

    const int w = std::min(780, std::max(320, W - safe.left - safe.right - 64));
    const int h = std::min(420, std::max(300, H - safe.top - safe.bottom - 64));
    const int x = safe.left + (W - safe.left - safe.right - w) / 2;
    const int y = safe.top + (H - safe.top - safe.bottom - h) / 2;
    const int ix = x + 48, inner_w = w - 96;
    ds::sheet_panel(ui, x, y, w, h, kRadiusDialog, kOverlay, 200, kGlassBorderBright);

    ui.icon(Icon::ControllerDisconnected, ix + 20, y + 60, 38, kWarning);
    fit_text(ui, T("Controller disconnected"), ix + 56, y + 40, kTypeSection, 24, inner_w - 64, kText,
             Weight::Bold);
    draw_wrapped(ui, T("Reconnect your controller to resume playing"), ix, y + 118, kTypeTitle, inner_w, 6,
                 muted_color(ui), Weight::Regular, Align::Left, 3);

    const int bh = 63;
    const int by = y + h - 48 - bh;
    draw_modal_cta(ui, ix, by, inner_w, bh, hit::kStreamPadLostContinue, T("Continue anyway"), true, true);
}

void stream_menu(Ui &ui, int focus, bool local_coop_on, bool local_coop_pending,
                 const std::string &title, bool cloud, int confirm_dialog, int confirm_focus,
                 int remaining_playtime_seconds, int active_tab, const SocialListView *social,
                 const AchievementSummary *game_achievement, int hud_mode) {
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    ui.clear({0, 0, 0, 0});
    const bool modal = confirm_dialog != 0;
    ui.set_hover_enabled(!modal);

    // Subtle dim scrim behind floating 520x1048 r=32 Guide drawer; tapping outside dismisses.
    ui.fill(0, 0, W, H, Color{0, 0, 0, 175});
    ui.hover(hit::kStreamMenuDismiss, 0, 0, W, H);

    const int px = safe.left + kGuideX;
    const int py = safe.top + kGuideY;
    const int pw = std::min(kGuideW, std::max(320, W - safe.left - safe.right - 2 * kGuideX));
    const int ph = H - safe.top - safe.bottom - 2 * kGuideY;
    const int pad = kGuidePad;
    const int card_x = px + pad;
    const int card_w = pw - 2 * pad;
    const int row_count_all = application::stream_menu_row_count(cloud);
    const bool tab_bar_focused = social && social->tab_bar_focused;
    const StreamMenuRowsLayout sml =
        compute_stream_menu_rows_layout(py, ph, row_count_all, tab_bar_focused ? -1 : focus);
    const bool compact_h = sml.compact_h;
    const bool ultra_compact = sml.ultra_compact;
    ds::sheet_panel(ui, px, py, pw, ph, kGuideRadius, kOverlay, 200, kGlassBorderBright);
    ui.hover(hit::kStreamMenuPanel, px, py, pw, ph);

    // Top Guide tabs: white Arched Cloud X tab 0, Fluent Trophy tab 1, Fluent People tab 2, Close X.
    draw_guide_tabs(ui, card_x, py + (compact_h ? 10 : kGuideRailY), card_w, active_tab, tab_bar_focused,
                    "Session", hit::kStreamTabBase, true, hit::kGuideClose, 0);

    // Divider below tab bar.
    const int top_div_y = py + (ultra_compact ? 72 : (compact_h ? 76 : 104));
    ui.fill(px + 24, top_div_y, pw - 48, 1, kHairline);

    // Section heading + active game/console subtitle with clean clearance before row 0.
    const char *tab_title = active_tab == guide_tab::kAchievements
                                ? "Achievements"
                                : (active_tab == guide_tab::kFriends
                                       ? "Friends"
                                       : (cloud ? "Cloud session" : "Remote Play session"));
    ui.text(T(tab_title), px + 28, py + (ultra_compact ? 78 : (compact_h ? 86 : 122)),
            ultra_compact ? kTypeTitle : kTypeSection, kText, Weight::Bold);

    const int footer_h = sml.footer_h;
    const int footer_top = sml.footer_top;
    if (active_tab == guide_tab::kAchievements && social) {
        const int list_y = py + (ultra_compact ? 116 : (compact_h ? 132 : 190));
        draw_achievements_list(ui, *social, card_x, list_y, card_w, footer_top - list_y - 12);
    } else if (active_tab == guide_tab::kFriends && social) {
        const int list_y = py + (ultra_compact ? 116 : (compact_h ? 132 : 190));
        draw_friends_list(ui, *social, card_x, list_y, card_w, footer_top - list_y - 12);
    } else {
        // Active title subtitle (with optional remaining playtime tag on Cloud).
        const std::string rem_label =
            cloud ? format_remaining_ui(remaining_playtime_seconds) : std::string();
        int sub_max = card_w - 8;
        const int sub_y = py + (ultra_compact ? 110 : (compact_h ? 122 : 166));
        if (!rem_label.empty()) {
            const int rw = ui.measure_raw(rem_label, kTypeBadge, Weight::Bold) + 22;
            ds::pill_badge(ui, rem_label, px + pw - 28 - rw, sub_y + 2, 26, alpha(kWarning, 44), kWarning,
                           kTypeBadge, 11, Weight::Bold);
            sub_max = std::max(140, card_w - rw - 18);
        }
        fit_text_raw(ui, title.empty() ? std::string(T("Session")) : title, px + 28, sub_y,
                     ultra_compact ? kTypeMeta : kTypeBody, 14, sub_max, muted_color(ui), Weight::Regular);

        // Clean Cloud (7) and Remote Play (8) session controls from single-source spec.
        enum class RowControl { Action, Toggle, HudCycle };
        auto row_icon = [cloud](application::StreamMenuAction a) -> Icon {
            using application::StreamMenuAction;
            switch (a) {
                case StreamMenuAction::ResumeOrXboxHome: return cloud ? Icon::Play : Icon::Home;
                case StreamMenuAction::RestartStream: return Icon::Reset;
                case StreamMenuAction::EndSession: return Icon::Power;
                case StreamMenuAction::BrowsePip: return Icon::PictureInPicture;
                case StreamMenuAction::PerformanceOverlay: return Icon::Gauge;
                case StreamMenuAction::LocalCoop: return Icon::Controller;
                case StreamMenuAction::RestartConsole: return Icon::Reset;
                case StreamMenuAction::QuitApp: return Icon::SignOut;
            }
            return Icon::Settings;
        };
        auto row_control = [](application::StreamMenuAction a) -> RowControl {
            using application::StreamMenuAction;
            if (a == StreamMenuAction::LocalCoop) return RowControl::Toggle;
            if (a == StreamMenuAction::PerformanceOverlay) return RowControl::HudCycle;
            return RowControl::Action;
        };
        const auto *rows = application::stream_menu_rows(cloud);
        const int row_count = row_count_all;
        const int clamped_hud = std::clamp(hud_mode, 0, xs::SettingsState::kHudModeCount - 1);

        const int iy0 = sml.rows_y0;
        const int igap = sml.row_gap;
        const int ih = sml.row_h;
        const int row_w = sml.scrollable ? (card_w - 10) : card_w;
        const int row_fs = ih < 52 ? kTypeMeta : kTypeBody;
        {
            std::optional<ScopedClipRect> clip;
            if (sml.scrollable) {
                clip.emplace(ui, px, iy0, pw, sml.avail_h);
            }
            for (int i = 0; i < row_count; ++i) {
                const int iy = iy0 + i * (ih + igap) - sml.scroll_y;
                if (sml.scrollable && (iy + ih <= iy0 || iy >= sml.clip_bottom)) continue;
                const bool f = ds::show_focus_ring(ui, !tab_bar_focused && focus == i);
                const bool hov = sml.scrollable
                                     ? hover_clipped(ui, hit::kStreamItemBase + i, card_x, iy, row_w, ih,
                                                     iy0, sml.clip_bottom)
                                     : ui.hover(hit::kStreamItemBase + i, card_x, iy, row_w, ih);
                ui.rounded(card_x, iy, row_w, ih, kRadiusCard, f || hov ? kGlassButtonHover : kCard);
                const Color ico_col = rows[i].danger ? kDanger : kText;
                const RowControl control = row_control(rows[i].action);
                ui.icon(row_icon(rows[i].action), card_x + 34, iy + ih / 2, ih < 52 ? 22 : 26, ico_col);
                std::string mode_label;
                int chip_w = 0;
                if (control == RowControl::HudCycle) {
                    mode_label = T(xs::SettingsState::kHudModes[clamped_hud]);
                    chip_w = std::clamp(ui.measure_raw(mode_label, kTypeCaption, Weight::Bold) + 28, 86, 132);
                }
                const int text_max =
                    control == RowControl::HudCycle
                        ? std::max(80, row_w - 64 - 16 - chip_w - 12)
                        : row_w - (control == RowControl::Toggle ? 160 : 108);
                fit_text(ui, T(rows[i].label), card_x + 64,
                         vcenter(ui, iy, ih, row_fs, Weight::Bold), row_fs, 14, text_max, kText,
                         Weight::Bold);
                if (control == RowControl::Toggle) {
                    draw_toggle(ui, card_x + row_w - 78, iy + (ih - kSettingsToggleH) / 2, local_coop_on);
                } else if (control == RowControl::HudCycle) {
                    const int px_chip = card_x + row_w - 16 - chip_w;
                    const int py_chip = iy + (ih - 32) / 2;
                    const Color chip_bg = clamped_hud > 0 ? kAccentCta : kGlassButton;
                    ui.rounded(px_chip, py_chip, chip_w, 32, kRadiusPill, chip_bg);
                    fit_text_raw(ui, mode_label, px_chip + chip_w / 2,
                                 vcenter(ui, py_chip, 32, kTypeCaption, Weight::Bold), kTypeCaption, 13, chip_w - 16,
                                 kText, Weight::Bold, Align::Center);
                } else {
                    ui.icon(Icon::ChevronRight, card_x + row_w - 28, iy + ih / 2, 20, muted_color(ui));
                }
                if (f) ds::focus_ring(ui, card_x, iy, row_w, ih, kRadiusCard, 1.0f, kFocusRing);
            }
        }
        if (sml.scrollable) {
            draw_slim_scrollbar(ui, px + pw - 10, iy0, sml.avail_h, sml.avail_h, sml.content_h, sml.scroll_y);
        }

        // Optional compact session note & achievement progress strip above footer dock.
        int info_y = sml.scrollable ? footer_top : (iy0 + row_count * (ih + igap) + 8);
        const bool has_ach =
            game_achievement != nullptr && (game_achievement->total > 0 || game_achievement->unlocked > 0);
        if (has_ach && info_y + 72 < footer_top) {
            const int pct = std::clamp(game_achievement->progress_pct, 0, 100);
            ui.rounded(card_x, info_y, card_w, 64, kRadiusCard, kCard);
            ui.icon(Icon::Trophy, card_x + 28, info_y + 32, 22, kAccentHighlight);
            ui.text(T("Achievements"), card_x + 54, info_y + 12, kTypeCaption, kTextSoft, Weight::Bold);
            std::string ach_text;
            if (game_achievement->total > 0) {
                char ach_buf[64];
                snprintf(ach_buf, sizeof ach_buf, "%d / %d (%d%%)", game_achievement->unlocked,
                         game_achievement->total, pct);
                ach_text = ach_buf;
            } else {
                ach_text = i18n::tr_replace(T("{n} unlocked"), "{n}",
                                            std::to_string(game_achievement->unlocked));
            }
            ui.text_raw(ach_text, card_x + card_w - 16, info_y + 12, kTypeCaption, muted_color(ui),
                        Weight::Bold, Align::Right);
            ui.progress_bar(card_x + 54, info_y + 42, card_w - 70, 8, static_cast<float>(pct) / 100.0f,
                            Color{255, 255, 255, 28}, kAccentCta);
            info_y += 74;
        }
        if (!modal && info_y + 24 < footer_top) {
            const char *note = local_coop_pending ? T("Restart the session to apply Local co-op.")
                                                  : T("Local co-op applies on the next session.");
            fit_text(ui, note, card_x + 4, info_y, kTypeBadge, 13, card_w - 8,
                     local_coop_pending ? kWarning : muted_color(ui), Weight::Regular);
        }
    }

    // Bottom quick-action icon dock inside Guide (all 4 buttons focusable & pointer-interactive).
    ui.fill(px + 24, footer_top, pw - 48, 1, kHairline);
    const Icon footer_icons[application::kStreamMenuDockCount] = {Icon::Bell, Icon::Controller, Icon::Settings,
                                                                 Icon::Power};
    const int dock_base_focus = application::stream_menu_row_count(cloud);
    const int dock_gap = compact_h ? 12 : 16;
    const int fw = (card_w - 3 * dock_gap) / 4;
    const int fh = ultra_compact ? 44 : (compact_h ? 50 : 64);
    const int fy = footer_top + (footer_h - fh) / 2;
    for (int i = 0; i < 4; ++i) {
        const int fx = card_x + i * (fw + dock_gap);
        const bool dock_f = ds::show_focus_ring(
            ui, active_tab == guide_tab::kPrimary && !tab_bar_focused && focus == dock_base_focus + i);
        const bool dock_hov = ui.hover(hit::kStreamDockBase + i, fx, fy, fw, fh);
        ui.rounded(fx, fy, fw, fh, kRadiusIcon, (dock_f || dock_hov) ? kGlassButtonHover : kCard);
        ui.icon(footer_icons[i], fx + fw / 2, fy + fh / 2, compact_h ? 22 : 26, i == 3 ? kDanger : kText);
        if (dock_f) ds::focus_ring(ui, fx, fy, fw, fh, kRadiusIcon, 1.0f, kFocusRing);
    }

    if (modal) {
        ui.set_hover_enabled(true);
        const char *title_t =
            confirm_dialog == 1 ? (cloud ? "End session?" : "Disconnect console?")
            : confirm_dialog == 2 ? "Quit app?"
                                  : "Restart Xbox?";
        const char *body =
            confirm_dialog == 1
                ? (cloud ? "This closes the game on the server."
                         : "Your console will stay on until you turn it off.")
            : confirm_dialog == 2
                ? "This ends your stream and closes the app."
                : "This restarts your console and ends Remote Play. Reconnect once it is back online.";
        const char *action =
            confirm_dialog == 1 ? (cloud ? "End" : "Disconnect")
            : confirm_dialog == 2 ? "Quit"
                                  : "Restart";
        const Icon icon = confirm_dialog == 1 ? Icon::Power : confirm_dialog == 2 ? Icon::SignOut : Icon::Reset;
        draw_confirm_modal(ui, title_t, body, action, confirm_focus, icon, confirm_dialog != 3);
    }
}

void stream_hint(Ui &ui, const std::string &text) {
    // Minimal top-left floating OpenXCloud Stream Guide pill (zero numeric telemetry, i18n-routed).
    const SafeInsets safe = ui.safe_insets();
    const char *label = T(text.c_str());
    const int fs = kTypeBody;
    const int tw = ui.measure(label, fs, Weight::Bold);
    const int x = 32 + safe.left, y = 28 + safe.top, h = 52;
    const int max_w = std::max(280, ui.width() - safe.left - safe.right - 64);
    const int w = std::clamp(56 + tw + 24, 210, std::min(640, max_w));
    ui.rounded(x, y, w, h, kRadiusPill, Color{27, 29, 32, 205});
    ui.rounded_outline(x, y, w, h, kRadiusPill, 1, kGlassBorderBright);
    ui.icon(Icon::Brand, x + 30, y + h / 2, 34, kText);
    fit_text(ui, label, x + 56, vcenter(ui, y, h, fs, Weight::Bold), fs, 15, w - 76, kText, Weight::Bold);
}

void stream_hud(Ui &ui, const application::StreamHudView &hud,
                const application::StreamHudHistory *history) {
    if (!hud.visible()) return;

    auto severity_color = [](application::HudSeverity s) -> Color {
        switch (s) {
            case application::HudSeverity::Healthy: return kBrandLime;
            case application::HudSeverity::Warning: return kWarning;
            case application::HudSeverity::Critical: return Color{255, 107, 107, 255};
            case application::HudSeverity::Neutral: return kTextSoft;
        }
        return kTextSoft;
    };

    const SafeInsets safe = ui.safe_insets();
    const int margin_x = (ui.width() < 760) ? 16 : 32;
    const int margin_y = (ui.height() < 640) ? 16 : 28;
    const int max_pill_w = std::max(240, ui.width() - safe.left - safe.right - 2 * margin_x);
    const int max_pill_h = std::max(100, ui.height() - safe.top - safe.bottom - 2 * margin_y);

    const Color label_col{255, 255, 255, 152};
    const Color sep_col{255, 255, 255, 30};
    const int pad_x = (max_pill_w < 460) ? 12 : 18;
    const int cell_gap = (max_pill_w < 460) ? 12 : 18;
    const int lv_gap = 7;

    auto measure_row = [&](const std::vector<application::HudMetric> &row, int label_fs, int value_fs) -> int {
        int total = 0;
        for (size_t i = 0; i < row.size(); ++i) {
            if (i > 0) total += cell_gap;
            if (!row[i].label.empty()) {
                total += ui.measure_raw(row[i].label, label_fs, Weight::Bold) + lv_gap;
            }
            total += ui.measure_raw(row[i].value, value_fs, Weight::Bold);
        }
        return total;
    };

    const int row1_label_fs = 14;
    const int row1_val_fs = 17;
    const int row2_label_fs = 13;
    const int row2_val_fs = 15;
    const bool detailed = hud.mode >= 2 && !hud.secondary.empty();
    const bool show_recovery = detailed && !hud.recovery.empty();
    const bool want_graphs = detailed && history != nullptr;

    const int w1 = measure_row(hud.primary, row1_label_fs, row1_val_fs);
    const int w2 = detailed ? measure_row(hud.secondary, row2_label_fs, row2_val_fs) : 0;
    const int w3 = show_recovery ? measure_row(hud.recovery, row2_label_fs, row2_val_fs) : 0;
    const int min_graph_w = want_graphs ? std::min(max_pill_w - 2 * pad_x, 480) : 0;
    const int content_w = std::max(std::max(w1, w2), std::max(w3, min_graph_w));
    const int pill_w = std::min(max_pill_w, content_w + 2 * pad_x);

    const int row1_h = std::max(36, ui.line_height(row1_val_fs, Weight::Bold) + 14);
    const int row2_h = std::max(30, ui.line_height(row2_val_fs, Weight::Bold) + 10);
    const int row3_h = std::max(28, ui.line_height(row2_val_fs, Weight::Bold) + 10);

    int pill_h = row1_h;
    if (detailed) pill_h += 1 + row2_h;
    if (show_recovery && pill_h + 1 + row3_h <= max_pill_h) pill_h += 1 + row3_h;
    const bool draw_recovery = show_recovery && (pill_h >= row1_h + 1 + row2_h + 1 + row3_h);

    const int graph_hdr_fs = 12;
    const int graph_hdr_h = std::max(16, ui.line_height(graph_hdr_fs, Weight::Bold) + 4);
    int graph_plot_h = 34;
    const int graph_pad_top = 8;
    const int graph_pad_bot = 10;
    bool draw_graphs = false;
    int graph_section_h = 0;
    if (want_graphs) {
        const int rem_h = max_pill_h - pill_h - 1;
        const int min_section = graph_pad_top + graph_hdr_h + 2 + 18 + graph_pad_bot;
        if (rem_h >= min_section) {
            graph_plot_h = std::min(34, rem_h - graph_pad_top - graph_hdr_h - 2 - graph_pad_bot);
            graph_section_h = graph_pad_top + graph_hdr_h + 2 + graph_plot_h + graph_pad_bot;
            pill_h += 1 + graph_section_h;
            draw_graphs = true;
        }
    }

    pill_h = std::min(pill_h, max_pill_h);
    const int px = std::max(safe.left + margin_x, ui.width() - margin_x - safe.right - pill_w);
    const int py = margin_y + safe.top;

    ui.rounded(px, py, pill_w, pill_h, kRadiusMd, Color{10, 12, 16, 200});
    ui.rounded_outline(px, py, pill_w, pill_h, kRadiusMd, 1, Color{255, 255, 255, 36});

    auto draw_row = [&](const std::vector<application::HudMetric> &row, int ry, int rh, int label_fs,
                        int value_fs) {
        int cx = px + pad_x;
        const int max_x = px + pill_w - pad_x;
        for (size_t i = 0; i < row.size(); ++i) {
            const auto &m = row[i];
            const int lw = m.label.empty() ? 0 : ui.measure_raw(m.label, label_fs, Weight::Bold);
            const int need_x = (i > 0 ? cell_gap : 0) + (m.label.empty() ? 0 : (lw + lv_gap)) + 16;
            if (cx + need_x > max_x) break;
            if (i > 0) {
                const int sx = cx + cell_gap / 2;
                ui.fill(sx, ry + 8, 1, std::max(4, rh - 16), sep_col);
                cx += cell_gap;
            }
            if (!m.label.empty()) {
                ui.text_raw(m.label, cx, vcenter(ui, ry, rh, label_fs, Weight::Bold), label_fs, label_col,
                            Weight::Bold);
                cx += lw + lv_gap;
            }
            const int avail = max_x - cx;
            if (avail <= 0) break;
            const int vw = fit_text_raw(ui, m.value, cx, vcenter(ui, ry, rh, value_fs, Weight::Bold),
                                        value_fs, 11, avail, severity_color(m.severity), Weight::Bold);
            cx += vw;
        }
    };

    int cur_y = py;
    draw_row(hud.primary, cur_y, row1_h, row1_label_fs, row1_val_fs);
    cur_y += row1_h;
    if (detailed) {
        ui.fill(px + 12, cur_y, pill_w - 24, 1, sep_col);
        cur_y += 1;
        draw_row(hud.secondary, cur_y, row2_h, row2_label_fs, row2_val_fs);
        cur_y += row2_h;
    }
    if (draw_recovery) {
        ui.fill(px + 12, cur_y, pill_w - 24, 1, sep_col);
        cur_y += 1;
        draw_row(hud.recovery, cur_y, row3_h, row2_label_fs, row2_val_fs);
        cur_y += row3_h;
    }
    if (draw_graphs && history != nullptr) {
        ui.fill(px + 12, cur_y, pill_w - 24, 1, sep_col);
        cur_y += 1 + graph_pad_top;

        // 3 compact 60-second sparkline/bar plots rendered purely with SDL_RenderFillRect /
        // SDL_RenderDrawRect (zero extra SDL_Texture allocations to preserve webOS 22-texture cap).
        const int inner_total_w = std::max(60, pill_w - 2 * pad_x);
        const int col_gap = (inner_total_w < 360) ? 6 : 12;
        const int col_w = std::max(24, (inner_total_w - 2 * col_gap) / 3);
        const int plot_y = cur_y + graph_hdr_h + 2;

        struct SeriesSpec {
            const char *title;
            application::HudGraphSeries series;
            int32_t min_scale;
        };
        const SeriesSpec specs[3] = {
            {"RTT 60s", application::HudGraphSeries::Rtt, 100},
            {"DT 60s", application::HudGraphSeries::Decode, 250},
            {"BR 60s", application::HudGraphSeries::Bitrate, 200},
        };

        auto format_peak = [](application::HudGraphSeries series, int32_t peak_val) -> std::string {
            if (peak_val < 0) return "--";
            if (series == application::HudGraphSeries::Rtt) return std::to_string(peak_val) + "ms";
            if (series == application::HudGraphSeries::Decode) {
                return application::fixed1(static_cast<uint32_t>(peak_val)) + "ms";
            }
            return application::fixed1(static_cast<uint32_t>(peak_val)) + "M";
        };

        auto bar_color = [&](application::HudGraphSeries series, int32_t val) -> Color {
            if (series == application::HudGraphSeries::Rtt) {
                if (val <= 60) return kBrandLime;
                if (val <= 120) return kWarning;
                return Color{255, 107, 107, 255};
            }
            if (series == application::HudGraphSeries::Decode) {
                if (val < 160) return kBrandLime;
                if (val < 330) return kWarning;
                return Color{255, 107, 107, 255};
            }
            return val > 0 ? Color{90, 214, 255, 255} : kWarning;
        };

        SDL_Renderer *ren = ui.renderer();
        if (ren) SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

        const size_t count = history->size();
        const size_t cap = application::StreamHudHistory::kCapacity;
        for (int s = 0; s < 3; ++s) {
            const int gx = px + pad_x + s * (col_w + col_gap);
            const int gw = (s == 2) ? std::max(24, (px + pill_w - pad_x) - gx) : col_w;
            const auto &spec = specs[s];

            int32_t peak_valid = -1;
            for (size_t i = 0; i < count; ++i) {
                const int32_t v = application::hud_sample_value(history->at(i), spec.series);
                if (v > peak_valid) peak_valid = v;
            }
            const int32_t scale_max =
                application::hud_graph_scale_max(*history, spec.series, spec.min_scale);
            const std::string peak_str = format_peak(spec.series, peak_valid);
            const int peak_w = fit_text_raw(
                ui, peak_str, gx + gw, vcenter(ui, cur_y, graph_hdr_h, graph_hdr_fs, Weight::Bold),
                graph_hdr_fs, 10, gw, kTextSoft, Weight::Bold, Align::Right);
            const int title_avail = gw - peak_w - 4;
            if (title_avail >= 16) {
                fit_text_raw(ui, spec.title, gx,
                             vcenter(ui, cur_y, graph_hdr_h, graph_hdr_fs, Weight::Bold), graph_hdr_fs,
                             10, title_avail, label_col, Weight::Bold);
            }

            if (!ren) continue;
            const SDL_Rect box{gx, plot_y, gw, graph_plot_h};
            SDL_SetRenderDrawColor(ren, 6, 8, 12, 165);
            SDL_RenderFillRect(ren, &box);

            // Subtle 50% horizontal reference line inside plot.
            const SDL_Rect mid{gx + 1, plot_y + graph_plot_h / 2, std::max(0, gw - 2), 1};
            SDL_SetRenderDrawColor(ren, 255, 255, 255, 20);
            SDL_RenderFillRect(ren, &mid);

            // Bars right-aligned over the 60-second window.
            const int inner_x = gx + 2;
            const int inner_y = plot_y + 2;
            const int inner_w = std::max(1, gw - 4);
            const int inner_h = std::max(1, graph_plot_h - 4);
            const size_t start_slot = (count < cap) ? (cap - count) : 0;
            for (size_t i = 0; i < count; ++i) {
                const int32_t v = application::hud_sample_value(history->at(i), spec.series);
                if (v < 0) continue;
                const int bh = application::hud_graph_bar_height(v, scale_max, inner_h);
                if (bh <= 0) continue;
                const size_t slot = start_slot + i;
                const int bx0 = inner_x + static_cast<int>((slot * static_cast<size_t>(inner_w)) / cap);
                const int bx1 = inner_x + static_cast<int>(((slot + 1) * static_cast<size_t>(inner_w)) / cap);
                int bw = std::max(1, bx1 - bx0 - ((bx1 - bx0 >= 3) ? 1 : 0));
                if (bx0 >= inner_x + inner_w) continue;
                bw = std::min(bw, inner_x + inner_w - bx0);
                const int by = inner_y + inner_h - bh;
                const Color bc = bar_color(spec.series, v);
                SDL_SetRenderDrawColor(ren, bc.r, bc.g, bc.b, bc.a);
                const SDL_Rect bar{bx0, by, bw, bh};
                SDL_RenderFillRect(ren, &bar);
            }

            SDL_SetRenderDrawColor(ren, 255, 255, 255, 36);
            SDL_RenderDrawRect(ren, &box);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Floating PiP window
// ---------------------------------------------------------------------------------------------
struct DockGeom {
    int px = 0, py = 0, pw = 0, ph = 0;
    PipRect video;
};

DockGeom dock_geom(const Ui &ui) {
    const PipDockGeom g = compute_pip_dock_geom(ui.layout_mode(), ui.width(), ui.height(), ui.safe_insets());
    DockGeom d;
    d.px = g.px;
    d.py = g.py;
    d.pw = g.pw;
    d.ph = g.ph;
    d.video = {g.video_x, g.video_y, g.video_w, g.video_h};
    return d;
}

void pip_overlay(Ui &ui, const std::string &title, bool live, bool paused) {
    const DockGeom d = dock_geom(ui);
    const PipRect r = d.video;
    const bool is_live = live && !paused;
    const int strip = r.y - d.py;
    ui.hover(hit::kPip, d.px, d.py, d.pw, d.ph);
    ds::sheet_panel(ui, d.px, d.py, d.pw, d.ph, kRadiusCard, kOverlay, 140,
                    is_live ? kAccentCta : kGlassBorderBright);

    const int dot = scaled(8);
    ui.rounded(r.x, d.py + (strip - dot) / 2, dot, dot, dot / 2, is_live ? kAccentHighlight : kWarning);
    ui.text(T(is_live ? "Live" : "Paused"), r.x + dot + scaled(7),
            vcenter(ui, d.py, strip, scaled(17), Weight::Bold), scaled(17),
            is_live ? kAccentHighlight : kWarning, Weight::Bold);

    if (is_live) {
        ui.clear_rect_transparent(r.x, r.y, r.w, r.h);
        ui.mask_corners(r.x, r.y, r.w, r.h, kRadiusSm, kOverlay);
    } else {
        ui.rounded(r.x, r.y, r.w, r.h, kRadiusSm, kStage);
        const int ccx = r.x + r.w / 2, ccy = r.y + r.h / 2;
        ui.icon(Icon::Pause, ccx, ccy - scaled(20), scaled(26), kWarning);
        ui.text(T("Stream paused"), ccx, ccy + scaled(14), scaled(19), kTextSoft, Weight::Regular,
                Align::Center);
    }
    fit_text(ui, title.empty() ? std::string(T("Session")) : title, r.x, r.y + r.h + scaled(11), scaled(19),
             scaled(14), r.w, kText, Weight::Bold, Align::Left);
}

PipRect pip_rect(const Ui &ui) { return dock_geom(ui).video; }

// ---------------------------------------------------------------------------------------------
// Floating toast overlay (shared by Home, Library, Consoles and Settings)
// ---------------------------------------------------------------------------------------------
namespace {

struct ToastBox {
    int x = 0, y = 0, w = 0, h = 0;
    WrappedLines lines;
};

int toast_available_right(const Ui &ui, bool pip) {
    const SafeInsets safe = ui.safe_insets();
    int right = ui.width() - kMargin - safe.right;
    if (pip) {
        const int left_of_pip = dock_geom(ui).px - kToastPipGap;
        if (left_of_pip > kMargin + safe.left + kToastMinW) right = std::min(right, left_of_pip);
    }
    return right;
}

ToastBox measure_toast_box(Ui &ui, const std::string &text, bool pip) {
    ToastBox box;
    const SafeInsets safe = ui.safe_insets();
    const int left = kMargin + safe.left, right = toast_available_right(ui, pip);
    const int max_w = std::max(kToastMinW, std::min(kToastMaxW, right - left));
    const int max_text_w = std::max(1, max_w - 2 * kToastPadX - kToastIcon - kToastGap);
    box.lines = wrap_lines(ui, text, kTypeBody, max_text_w, Weight::Regular);
    if (!box.lines || box.lines->empty())
        box.lines = std::make_shared<const std::vector<std::string>>(1, std::string());
    int natural = 0;
    for (const auto &line : *box.lines)
        natural = std::max(natural, ui.measure_raw(line, kTypeBody, Weight::Regular));
    const int text_w = std::min(natural, max_text_w);
    const int min_w = std::min(kToastMinW, max_w);
    box.w = std::clamp(text_w + 2 * kToastPadX + kToastIcon + kToastGap, min_w, max_w);
    if (box.w & 1) box.w++;
    const int lh = ui.line_height(kTypeBody, Weight::Regular);
    const int text_h =
        application::wrapped_text_height(static_cast<int>(box.lines->size()), lh, kToastLineGap);
    const int content_h = std::max(kToastIcon, text_h);
    box.h = content_h + 2 * kToastPadY;
    if (box.h & 1) box.h++;
    box.x = left + (right - left - box.w) / 2;
    return box;
}

std::vector<ToastBox> layout_toasts(Ui &ui, const std::vector<std::string> &messages, bool pip) {
    std::vector<ToastBox> boxes;
    if (messages.empty()) return boxes;
    const int n = std::min<int>(static_cast<int>(messages.size()), application::kMaxToasts);
    const int start = static_cast<int>(messages.size()) - n;
    int cursor_bottom = ui.height() - ui.safe_insets().bottom - kHintBottom - kHintKeyH - kToastBottomGap;
    for (int i = static_cast<int>(messages.size()) - 1; i >= start; i--) {
        ToastBox box = measure_toast_box(ui, messages[static_cast<size_t>(i)], pip);
        box.y = cursor_bottom - box.h;
        cursor_bottom = box.y - kToastStackGap;
        boxes.push_back(std::move(box));
    }
    return boxes;
}

}  // namespace

int toast_overlay_height(Ui &ui, const std::vector<std::string> &messages, bool pip) {
    if (messages.empty()) return 0;
    const auto boxes = layout_toasts(ui, messages, pip);
    int h = 0;
    for (size_t i = 0; i < boxes.size(); i++) {
        if (i) h += kToastStackGap;
        h += boxes[i].h;
    }
    return h;
}

void toast_overlay(Ui &ui, const std::vector<std::string> &messages, bool pip) {
    const auto boxes = layout_toasts(ui, messages, pip);
    for (const auto &box : boxes) {
        const int radius = box.lines && box.lines->size() <= 1 ? kRadiusPill : kRadiusCard;
        ds::sheet_panel(ui, box.x, box.y, box.w, box.h, radius, kOverlay, 170, kGlassBorderBright);
        ui.icon(Icon::Info, box.x + kToastPadX + kToastIcon / 2, box.y + box.h / 2, kToastIcon,
                kAccentHighlight);
        const int text_h = wrap_height(ui, box.lines, kTypeBody, kToastLineGap, Weight::Regular);
        draw_text_lines(ui, box.lines, box.x + kToastPadX + kToastIcon + kToastGap,
                        box.y + (box.h - text_h) / 2, kTypeBody, kToastLineGap, kText, Weight::Regular);
    }
}

}  // namespace xs::screens
