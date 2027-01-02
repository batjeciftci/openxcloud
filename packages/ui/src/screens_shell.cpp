// XDS Shell Header [0,0,1920,129], floating 520x1048 r=32 Guide drawer,
// floating 480x1048 r=32 right-anchored Profile sheet, and XDS r=32 modal dialogs.
#include "screens_internal.hpp"
#include "design_system.hpp"
#include "i18n.hpp"
#include "application/shell_focus.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// XDS System & Update Modal Dialog (780px r=32 #1B1D20FA sheet, 683x63 bottom-docked CTAs)
// ---------------------------------------------------------------------------------------------

void draw_modal_dialog(Ui &ui, const ModalDialogSpec &spec, int focus, double t) {
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const bool is_tv = (mode == LayoutMode::Tv);
    const int avail_w = std::max(320, W - safe.left - safe.right - (is_tv ? 48 : 32));
    const int avail_h = std::max(300, H - safe.top - safe.bottom - (is_tv ? 48 : 32));
    const bool has_qr = !spec.qr_url.empty();
    const bool has_lines = !spec.body_lines.empty();
    const int w = std::min(has_lines ? 920 : kDialogW, avail_w);
    const int h = std::min(has_lines ? 660 : (has_qr ? 640 : 480), avail_h);
    const int x = safe.left + (W - safe.left - safe.right - w) / 2;
    const int y = safe.top + (H - safe.top - safe.bottom - h) / 2;
    const int pad = (w < 640) ? 28 : 48;
    const bool compact_h = !is_tv && h < 500;

    ui.fill(0, 0, W, H, kScrim);
    ds::sheet_panel(ui, x, y, w, h, kRadiusDialog, kElevation2Translucent, 180, kGlassBorderBright);

    // Top-right close X (always interactive on every modal that renders an X).
    const int close_s = 48;
    const int close_x = x + w - (pad < 40 ? 20 : 24) - close_s;
    const int close_y = y + (compact_h ? 22 : 32);
    const bool hov_close = ui.hover(hit::kDialogCancel, close_x, close_y, close_s, close_s);
    if (hov_close) ui.rounded(close_x, close_y, close_s, close_s, kRadiusPill, kGlassButton);
    ui.icon(Icon::Close, close_x + close_s / 2, close_y + close_s / 2, 24, kText);

    // Header icon + title (exact TV coordinates when is_tv).
    const int hdr_cy = is_tv ? (y + 61) : (close_y + close_s / 2);
    const int hdr_icon_x = is_tv ? (x + 67) : (x + pad + 19);
    const int hdr_title_x = is_tv ? (x + 102) : (x + pad + 52);
    const int hdr_title_y = is_tv ? (y + 40) : vcenter(ui, close_y, close_s, kTypeSection, Weight::Bold);
    if (spec.spinner) {
        ui.spinner(hdr_icon_x, hdr_cy, 19, t, spec.icon_color);
    } else {
        ui.icon(spec.icon, hdr_icon_x, hdr_cy, is_tv ? 38 : 36, spec.icon_color);
    }
    fit_text_raw(ui, spec.title, hdr_title_x, hdr_title_y, kTypeSection, 20,
                 std::max(120, close_x - hdr_title_x - 12), kText, Weight::Bold);

    // Stacked bottom-docked CTAs (exact TV positions when is_tv).
    const int bw = is_tv ? (has_lines ? (w - 96) : std::min(kDialogButtonW, w - 96)) : std::max(200, w - 2 * pad);
    const int bh = (mode == LayoutMode::PhonePortrait) ? 72 : kDialogButtonH;
    const int bx = is_tv ? (x + 48) : (x + pad);
    const bool two = !spec.secondary.empty();
    const int by2 = is_tv ? (y + h - 87) : (y + h - 24 - bh);
    const int by1 = is_tv ? (two ? (y + h - 166) : (y + h - 98))
                          : (two ? (by2 - (compact_h ? 10 : 16) - bh) : by2);
    const int content_top = is_tv ? (has_lines ? (y + 108) : (has_qr ? (y + 114) : (y + 118)))
                                  : (close_y + close_s + (compact_h ? 16 : 26));
    const int content_bottom = is_tv ? (y + h - 182) : (by1 - (compact_h ? 16 : 22));

    // Body + optional real scannable qrcodegen QR matrix (stacked on narrow or PhonePortrait).
    if (has_qr) {
        const bool stack_qr = (w < 600 || mode == LayoutMode::PhonePortrait);
        const int qr_sz = stack_qr ? std::min(168, std::max(120, (content_bottom - content_top) / 2 - 20))
                                   : std::min(232, std::max(148, std::min(w / 3, content_bottom - content_top - 32)));
        const int qr_x = stack_qr ? (x + (w - qr_sz) / 2) : (x + w - pad - qr_sz);
        const int qr_y = stack_qr ? (content_bottom - qr_sz - 28) : (content_top + 6);
        const int left_x = x + pad;
        const int left_w = stack_qr ? (w - 2 * pad) : std::max(160, qr_x - left_x - 24);
        const int text_bottom = stack_qr ? (qr_y - 12) : content_bottom;
        int cy = content_top;
        if (!spec.body.empty()) {
            cy = draw_wrapped(ui, spec.body, left_x, cy, kTypeTitle, left_w, 6, muted_color(ui),
                              Weight::Regular, Align::Left, stack_qr ? 3 : 4);
        }
        if (!spec.details.empty() && cy + 20 < text_bottom) {
            const int note_max_lines = 3;
            int note_h = 0;
            if (!spec.qr_note.empty()) {
                const WrappedLines note_lines =
                    wrap_lines(ui, spec.qr_note, kTypeMeta, left_w, Weight::Bold);
                const int note_count =
                    note_lines ? std::min<int>(static_cast<int>(note_lines->size()), note_max_lines) : 0;
                const int note_lh = ui.line_height(kTypeMeta, Weight::Bold);
                note_h = note_count > 0 ? note_count * note_lh + (note_count - 1) * 4 : 0;
            }
            const int note_reserve = note_h > 0 ? note_h + 12 : 0;
            int details_y = cy + 12;
            const int details_bottom = text_bottom - note_reserve;
            const int title_lh = ui.line_height(kTypeCaption, Weight::Bold);
            const int detail_step = std::max(1, ui.line_height(kTypeCaption, Weight::Regular) + 4);
            if (!spec.details_title.empty() && details_y + title_lh + 6 + detail_step <= details_bottom) {
                fit_text_raw(ui, spec.details_title, left_x, details_y, kTypeCaption, 13, left_w,
                             kTextSoft, Weight::Bold);
                details_y += title_lh + 6;
            }
            const int detail_avail = details_bottom - details_y;
            if (detail_avail >= detail_step) {
                const int detail_lines = std::clamp(detail_avail / detail_step, 1, 6);
                draw_wrapped(ui, spec.details, left_x, details_y, kTypeCaption, left_w, 4,
                             muted_color(ui), Weight::Regular, Align::Left, detail_lines);
            }
            if (!spec.qr_note.empty() && note_h > 0) {
                draw_wrapped(ui, spec.qr_note, left_x, text_bottom - note_h, kTypeMeta, left_w, 4,
                             kAccentHighlight, Weight::Bold, Align::Left, note_max_lines);
            }
        } else if (!spec.qr_note.empty() && cy + 20 < text_bottom) {
            const int note_y = std::min(text_bottom - 24, std::max(cy + 12, content_top + 64));
            const int step = std::max(1, ui.line_height(kTypeMeta, Weight::Bold) + 4);
            const int avail_h = std::max(step, text_bottom - note_y);
            const int note_lines = std::clamp(avail_h / step, 1, 6);
            draw_wrapped(ui, spec.qr_note, left_x, note_y, kTypeMeta, left_w, 4,
                         kAccentHighlight, Weight::Bold, Align::Left, note_lines);
        }
        if (!ui.qr(spec.qr_url, qr_x, qr_y, qr_sz)) {
            ui.rounded(qr_x, qr_y, qr_sz, qr_sz, kRadiusTile, kBase);
            ui.text(T("QR unavailable"), qr_x + qr_sz / 2, vcenter(ui, qr_y, qr_sz, kTypeSmall, Weight::Regular),
                    kTypeSmall, muted_color(ui), Weight::Regular, Align::Center);
        }
        std::string short_url = spec.qr_url;
        for (const char *pfx : {"https://", "http://"})
            if (short_url.rfind(pfx, 0) == 0) short_url.erase(0, std::strlen(pfx));
        fit_text_raw(ui, short_url, qr_x + qr_sz / 2, qr_y + qr_sz + 8, kTypeCaption, 12, qr_sz + 32,
                     muted_color(ui), Weight::Regular, Align::Center);
    } else if (has_lines) {
        const int box_x = x + pad;
        const int box_y = content_top;
        const int box_w = w - 2 * pad;
        const int line_count = static_cast<int>(std::min<size_t>(spec.body_lines.size(), 12));
        const int note_space = spec.footer_note.empty() ? 0 : 34;
        const int box_h = std::max(80, content_bottom - box_y - note_space);
        ui.rounded(box_x, box_y, box_w, box_h, kRadiusCard, Color{10, 12, 16, 235});
        ui.rounded_outline(box_x, box_y, box_w, box_h, kRadiusCard, 1, kHairline);
        const int pad_x = 24;
        const int pad_y = 16;
        const int usable_h = std::max(1, box_h - 2 * pad_y);
        const int row_step = std::min(40, usable_h / std::max(1, line_count));
        const int start_y = box_y + pad_y + std::max(0, (usable_h - row_step * line_count) / 2);
        for (int i = 0; i < line_count; ++i) {
            const int ly = start_y + i * row_step;
            const std::string &line = spec.body_lines[static_cast<size_t>(i)];
            const Color line_col = line.rfind("Error:", 0) == 0 && line != "Error: none"
                                       ? kWarning
                                       : kText;
            fit_text_raw(ui, line, box_x + pad_x,
                         vcenter(ui, ly, row_step, kTypeBody, Weight::Regular),
                         kTypeBody, 16, box_w - 2 * pad_x, line_col, Weight::Regular);
        }
        if (!spec.footer_note.empty()) {
            fit_text_raw(ui, spec.footer_note, box_x, box_y + box_h + 8, kTypeCaption, 14, box_w,
                         muted_color(ui), Weight::Regular);
        }
    } else if (!spec.body.empty()) {
        draw_wrapped(ui, spec.body, x + pad, content_top + 6, kTypeTitle, w - 2 * pad, 6, muted_color(ui),
                     Weight::Regular, Align::Left, 5);
    }

    const bool hov_ok = ui.hover(hit::kDialogConfirm, bx, by1, bw, bh);
    const bool f_ok = ds::show_focus_ring(ui, !two || focus == 0);
    const Color primary_bg = spec.primary_danger
                                 ? (f_ok || hov_ok ? Color{204, 24, 30, 255} : kDanger)
                                 : (f_ok || hov_ok ? kAccentCtaHover : kAccentCta);
    ui.rounded(bx, by1, bw, bh, kRadiusIcon, primary_bg);
    fit_text_raw(ui, spec.primary, bx + bw / 2, vcenter(ui, by1, bh, kTypeTitle, Weight::Bold),
                 kTypeTitle, 18, bw - 32, kText, Weight::Bold, Align::Center);
    if (f_ok) ds::focus_ring(ui, bx, by1, bw, bh, kRadiusIcon, 1.0f, kFocusRing);

    if (two) {
        const bool hov_cancel = ui.hover(hit::kDialogCancel, bx, by2, bw, bh);
        const bool f_cancel = ds::show_focus_ring(ui, focus == 1);
        ds::glass_surface(ui, bx, by2, bw, bh, kRadiusIcon, f_cancel, hov_cancel);
        fit_text_raw(ui, spec.secondary, bx + bw / 2, vcenter(ui, by2, bh, kTypeTitle, Weight::Bold),
                     kTypeTitle, 18, bw - 32, kText, Weight::Bold, Align::Center);
    }
}

void draw_confirm_modal(Ui &ui, const char *title, const std::string &body, const char *action, int focus,
                        Icon icon, bool danger) {
    ModalDialogSpec spec;
    spec.title = T(title);
    spec.body = body.empty() ? std::string() : std::string(T(body.c_str()));
    spec.primary = T(action);
    spec.secondary = T("Cancel");
    spec.icon = icon;
    spec.icon_color = danger ? kDanger : kAccentHighlight;
    spec.primary_danger = danger;
    draw_modal_dialog(ui, spec, focus, 0.0);
}

std::string console_type_label(const std::string &type) {
    const char *name = console_type_display_name(type);
    if (std::strcmp(name, "Xbox console") == 0) return std::string(T(name));
    return std::string(name);
}

Icon console_type_icon(const std::string &type) {
    if (type == "XboxSeriesX") return Icon::XboxSeriesX;
    if (type == "XboxSeriesS") return Icon::XboxSeriesS;
    if (type == "XboxOne" || type == "XboxOneS" || type == "XboxOneX") return Icon::XboxOne;
    return Icon::XboxSeriesX;
}

PowerInfo pretty_power(const Ui &ui, ConsoleStatus status) {
    if (status == ConsoleStatus::Online) return {T("Available: Online"), kAccentHighlight};
    if (status == ConsoleStatus::Standby) return {T("Available: Connected Standby"), kAccentBright};
    return {T("Offline"), muted_color(ui)};
}

namespace {
constexpr int kGuideAchCardH = 84;
constexpr int kGuideAchGap = 12;
constexpr int kGuideFriendRowH = 76;
constexpr int kGuideFriendGap = 12;
constexpr int kGuideListTopY = 200;

struct OwnPresenceStyle {
    const char *label = "Signed in";
    bool show_dot = false;
    Color dot_color{0, 0, 0, 0};
    Color text_color = kTextSoft;
    Color pill_bg = kGlassButton;
    Color pill_border = kGlassBorderBright;
};

OwnPresenceStyle own_presence_style(const Ui &ui, OwnPresenceStatus status) {
    const Color slate = muted_color(ui);
    switch (status) {
        case OwnPresenceStatus::Online:
            return {"Online", true, kAccentBright, kAccentHighlight,
                    alpha(kAccentCta, 52), kAccentCta};
        case OwnPresenceStatus::Away:
            return {"Away", true, kWarning, kWarning,
                    alpha(kWarning, 42), kWarning};
        case OwnPresenceStatus::AppearOffline:
            return {"Appear offline", true, kDividerSubtle, slate,
                    alpha(kDividerSubtle, 56), kDividerSubtle};
        case OwnPresenceStatus::Offline:
            return {"Offline", true, kDividerSubtle, slate,
                    alpha(kDividerSubtle, 56), kDividerSubtle};
        case OwnPresenceStatus::Unknown:
        default:
            return {"Signed in", false, Color{0, 0, 0, 0}, slate,
                    alpha(kDividerSubtle, 44), kGlassBorderBright};
    }
}
}  // namespace

int guide_social_visible_rows(int tab, int screen_h, bool in_stream) {
    (void)in_stream;
    const int list_h = std::max(1, (screen_h - 130) - kGuideListTopY);
    if (tab == guide_tab::kAchievements)
        return application::social_visible_rows(list_h, kGuideAchCardH, kGuideAchGap);
    if (tab == guide_tab::kFriends)
        return application::social_visible_rows(list_h, kGuideFriendRowH, kGuideFriendGap);
    return 1;
}

void status_dot(Ui &ui, Color c, int cx, int cy, int r) {
    ui.rounded(cx - r, cy - r, r * 2, r * 2, r, c);
}

// Exact xbox-tv-ui-port Guide top tabs:
// Tab 0: Monochrome white Arched Cloud X mark (42x42)
// Tab 1: Fluent Trophy (30x30)
// Tab 2: Fluent People (30x30)
// Active tab gets #6FDC94 3px bottom accent bar; right side has CloseX [464, 44, 48, 48].
void draw_guide_tabs(Ui &ui, int x, int y, int w, int active_tab, bool bar_focused,
                     const char *first_label, int hit_base, bool in_stream,
                     int close_hit_id, int profile_hit_id) {
    (void)first_label;
    (void)in_stream;
    (void)profile_hit_id;
    const int tw = kGuideTabW;  // 68
    const int th = kGuideTabH;  // 60
    const int pitch = 84;
    const Icon tab_icons[3] = {Icon::Brand, Icon::Trophy, Icon::Users};
    for (int i = 0; i < 3; i++) {
        const int tx = x + i * pitch;
        const bool sel = active_tab == i;
        const bool focused = ds::show_focus_ring(ui, sel && bar_focused);
        const bool hov = ui.hover(hit_base + i, tx, y, tw, th);
        if (focused) {
            ui.rounded(tx, y, tw, th, kRadiusIcon, kGlassButtonFocus);
        } else if (sel) {
            ui.rounded(tx, y, tw, th, kRadiusIcon, Color{255, 255, 255, 22});
        } else if (hov) {
            ui.rounded(tx, y, tw, th, kRadiusIcon, kGlassButtonHover);
        }
        const Color ic = (sel || focused || hov) ? kText : muted_color(ui);
        if (i == 0) {
            ui.icon(Icon::Brand, tx + tw / 2, y + th / 2, 42, ic);
        } else {
            ui.icon(tab_icons[i], tx + tw / 2, y + th / 2, 30, ic);
        }
        if (sel) {
            ui.rounded(tx + 18, y + th - 4, tw - 36, 3, 2, kAccentHighlight);
        }
        if (focused) {
            ds::focus_ring(ui, tx, y, tw, th, kRadiusIcon, 1.0f, kFocusRing);
        }
    }
    if (close_hit_id != 0) {
        const int cs = kGuideCloseBtn;  // 48
        const int cx = x + w - cs;
        const int cy = y + 4;
        const bool hov_close = ui.hover(close_hit_id, cx, cy, cs, cs);
        if (hov_close) ui.rounded(cx, cy, cs, cs, kRadiusPill, kGlassButtonHover);
        ui.icon(Icon::Close, cx + cs / 2, cy + cs / 2, 24, hov_close ? kText : muted_color(ui));
    }
}

namespace {

void draw_achievements_list_impl(Ui &ui, const SocialListView &social, int x, int y, int w, int h,
                                 double t, MotionTier tier) {
    if (h <= 0 || w <= 0) return;
    if (social.achievements_loading && social.achievements.empty()) {
        // Exact xbox-tv-ui-port dark shimmer skeletons for Achievements loading
        for (int i = 0; i < 5; i++) {
            const int sy = y + i * (kGuideAchCardH + kGuideAchGap);
            if (sy + kGuideAchCardH > y + h) break;
            ds::shimmer_tile(ui, x, sy, w, kGuideAchCardH, kRadiusTile, t, tier, kElevation2,
                             -static_cast<float>(i) * 0.06f);
        }
        return;
    }
    if (social.achievements_unavailable) {
        ui.icon(Icon::Info, x + w / 2, y + h / 2 - 24, 34, muted_color(ui));
        draw_wrapped(ui, T("Xbox Live social info unavailable"), x + w / 2, y + h / 2 + 12,
                     kTypeSmall, w - 32, 4, muted_color(ui), Weight::Regular, Align::Center, 2);
        return;
    }
    if (social.achievements.empty()) {
        ui.icon(Icon::Trophy, x + w / 2, y + h / 2 - 24, 34, muted_color(ui));
        draw_wrapped(ui, T("No recent achievements yet"), x + w / 2, y + h / 2 + 12, kTypeSmall,
                     w - 32, 4, muted_color(ui), Weight::Regular, Align::Center, 2);
        return;
    }
    const int card_h = kGuideAchCardH;
    const int gap = kGuideAchGap;
    const int visible = application::social_visible_rows(h, card_h, gap);
    const int n = static_cast<int>(social.achievements.size());
    const int max_scroll = std::max(0, n - visible);
    const int start = application::clamp_social_scroll(social.scroll, n, visible);
    const int end = std::min(n, start + visible);
    const int bar_room = n > visible ? 10 : 0;
    const int cw = w - bar_room;
    int cy = y;
    for (int i = start; i < end; i++) {
        const auto &a = social.achievements[static_cast<size_t>(i)];
        ui.rounded(x, cy, cw, card_h, kRadiusTile, kCard);
        const int pct = std::clamp(a.progress_pct, 0, 100);
        ui.icon(Icon::Trophy, x + 33, cy + card_h / 2, 30,
                pct >= 100 ? kAccentHighlight : muted_color(ui));
        const std::string title = a.title_name.empty() ? std::string(T("Cloud game")) : a.title_name;
        fit_text_raw(ui, title, x + 62, cy + 12, kTypeMeta, 15, cw - 144, kText, Weight::Bold);
        std::string score_text;
        if (a.current_score > 0) {
            score_text = std::to_string(a.current_score) + " G";
        } else if (a.total > 0) {
            score_text = std::to_string(a.unlocked) + "/" + std::to_string(a.total);
        }
        if (!score_text.empty()) {
            ui.text_raw(score_text, x + cw - 16, cy + 14, kTypeCaption,
                        pct >= 100 ? kAccentHighlight : muted_color(ui), Weight::Bold, Align::Right);
        }
        if (pct < 100) {
            ui.progress_bar(x + 62, cy + 48, cw - 146, 8, static_cast<float>(pct) / 100.0f,
                            kDividerSubtle, kAccentCta);
            ui.text_raw(std::to_string(pct) + "%", x + cw - 16, cy + 42, 16, muted_color(ui),
                        Weight::Bold, Align::Right);
        } else {
            ui.text_raw(T("Unlocked"), x + 62, cy + 44, kTypeCaption, muted_color(ui), Weight::Regular);
        }
        cy += card_h + gap;
    }
    if (n > visible) {
        const int sw = 4;
        const int sx = x + w - sw;
        const int track_h = std::max(40, end > start ? (end - start) * (card_h + gap) - gap : h);
        const int thumb_h = std::max(28, track_h * visible / n);
        const int thumb_y = y + (track_h - thumb_h) * start / std::max(1, max_scroll);
        ui.rounded(sx, y, sw, track_h, sw / 2, alpha(kSurfaceHigh, 180));
        ui.rounded(sx, thumb_y, sw, thumb_h, sw / 2, muted_color(ui));
    }
}

void draw_friends_list_impl(Ui &ui, const SocialListView &social, int x, int y, int w, int h,
                            double t, MotionTier tier) {
    if (h <= 0 || w <= 0) return;
    if (social.friends_loading && social.friends.empty()) {
        for (int i = 0; i < 5; i++) {
            const int sy = y + i * (kGuideFriendRowH + kGuideFriendGap);
            if (sy + kGuideFriendRowH > y + h) break;
            ds::shimmer_tile(ui, x, sy, w, kGuideFriendRowH, kRadiusTile, t, tier, kElevation2,
                             -static_cast<float>(i) * 0.06f);
        }
        return;
    }
    if (social.friends_unavailable) {
        ui.icon(Icon::Info, x + w / 2, y + h / 2 - 24, 34, muted_color(ui));
        draw_wrapped(ui, T("Xbox Live social info unavailable"), x + w / 2, y + h / 2 + 12,
                     kTypeSmall, w - 32, 4, muted_color(ui), Weight::Regular, Align::Center, 2);
        return;
    }
    if (social.friends.empty()) {
        ui.icon(Icon::Users, x + w / 2, y + h / 2 - 24, 34, muted_color(ui));
        draw_wrapped(ui, T("No friends online right now"), x + w / 2, y + h / 2 + 12, kTypeSmall,
                     w - 32, 4, muted_color(ui), Weight::Regular, Align::Center, 2);
        return;
    }
    const int row_h = kGuideFriendRowH;
    const int gap = kGuideFriendGap;
    const int visible = application::social_visible_rows(h, row_h, gap);
    const int n = static_cast<int>(social.friends.size());
    const int max_scroll = std::max(0, n - visible);
    const int start = application::clamp_social_scroll(social.scroll, n, visible);
    const int end = std::min(n, start + visible);
    const int bar_room = n > visible ? 10 : 0;
    const int cw = w - bar_room;
    int ry = y;
    for (int i = start; i < end; i++) {
        const auto &fr = social.friends[static_cast<size_t>(i)];
        ui.rounded(x, ry, cw, row_h, kRadiusTile, kCard);
        const int av = 44;
        const int ax = x + 16;
        const int ay = ry + (row_h - av) / 2;
        ui.rounded(ax, ay, av, av, av / 2, kAvatarBackdrop);
        ui.icon(Icon::User, ax + av / 2, ay + av / 2, 26, kText);
        ui.rounded(ax + av - 11, ay + av - 11, 12, 12, 6, kCard);
        ui.rounded(ax + av - 9, ay + av - 9, 8, 8, 4, fr.online ? kAccentBright : kDividerSubtle);
        const std::string &name = !fr.gamertag.empty() ? fr.gamertag : fr.display_name;
        const int tx = ax + av + 16;
        const int tw = std::max(60, cw - (tx - x) - 16);
        fit_text_raw(ui, name.empty() ? std::string(T("Player")) : name, tx, ry + 13, kTypeMeta,
                     14, tw, kText, Weight::Bold);
        std::string sub;
        if (fr.in_game && !fr.current_title.empty()) sub = fr.current_title;
        else if (!fr.presence_text.empty()) sub = fr.presence_text;
        else sub = T(fr.online ? "Online" : "Offline");
        fit_text_raw(ui, sub, tx, ry + 43, kTypeCaption, 13, tw, muted_color(ui), Weight::Regular);
        ry += row_h + gap;
    }
    if (n > visible) {
        const int sw = 4;
        const int sx = x + w - sw;
        const int track_h = std::max(40, end > start ? (end - start) * (row_h + gap) - gap : h);
        const int thumb_h = std::max(28, track_h * visible / n);
        const int thumb_y = y + (track_h - thumb_h) * start / std::max(1, max_scroll);
        ui.rounded(sx, y, sw, track_h, sw / 2, alpha(kSurfaceHigh, 180));
        ui.rounded(sx, thumb_y, sw, thumb_h, sw / 2, muted_color(ui));
    }
}

}  // namespace

void draw_achievements_list(Ui &ui, const SocialListView &social, int x, int y, int w, int h) {
    draw_achievements_list_impl(ui, social, x, y, w, h, 0.0, MotionTier::Minimal);
}

void draw_friends_list(Ui &ui, const SocialListView &social, int x, int y, int w, int h) {
    draw_friends_list_impl(ui, social, x, y, w, h, 0.0, MotionTier::Minimal);
}

void draw_guide_overlay(Ui &ui, const Shell &sh, double t, float progress = 1.0f,
                        MotionTier tier = MotionTier::Fluid) {
    const float p = motion::clamp01(progress);
    const SafeInsets safe = ui.safe_insets();
    ds::sheet_scrim(ui, p, 158);
    const int slide_x = -static_cast<int>(std::lround((1.0f - p) * 540.0f));
    const int px = safe.left + kGuideX + slide_x;
    const int py = safe.top + kGuideY;
    const int pw = std::min(kGuideW, ui.width() - safe.left - safe.right - 2 * kGuideX);
    const int ph = ui.height() - safe.top - safe.bottom - 2 * kGuideY;
    const int rx = px + kGuidePad;
    const int inner_w = pw - 2 * kGuidePad;
    int focused_slot = -1;
    if (sh.guide_tab == guide_tab::kPrimary && !sh.social.tab_bar_focused) {
        if (sh.overlay_focus == guide_focus::kProfile) {
            focused_slot = 0;
        } else if (sh.has_last_played && sh.overlay_focus == guide_focus::kLastPlayed) {
            focused_slot = 1;
        } else {
            const int nav_base = sh.has_last_played ? 2 : 1;
            if (sh.overlay_focus == guide_focus::kHome) focused_slot = nav_base + 0;
            else if (sh.overlay_focus == guide_focus::kLibrary) focused_slot = nav_base + 1;
            else if (sh.overlay_focus == guide_focus::kConsoles) focused_slot = nav_base + 2;
            else if (sh.overlay_focus == guide_focus::kRecent) focused_slot = nav_base + 3;
            else if (sh.overlay_focus == guide_focus::kSearch) focused_slot = nav_base + 4;
        }
    }
    const GuideRowsLayout gl = compute_guide_rows_layout(py, ph, sh.has_last_played, focused_slot);
    const bool compact_h = gl.compact_h;
    const bool ultra_compact = gl.ultra_compact;

    ds::sheet_panel(ui, px, py, pw, ph, kGuideRadius, kElevation2Translucent, 190, kGlassBorderBright);

    // Top Guide Tabs: Arched Cloud X (0), Trophy (1), People (2) + Close X
    const int rail_y = compact_h ? 12 : 24;
    const int tabs_x = (!compact_h && pw == kGuideW) ? (px + 28) : (px + kGuidePad);
    const int tabs_w = (!compact_h && pw == kGuideW) ? (pw - 56) : inner_w;
    draw_guide_tabs(ui, tabs_x, py + rail_y, tabs_w, sh.guide_tab, sh.social.tab_bar_focused,
                    "Guide", hit::kGuideTabBase, false, hit::kGuideClose, 0);

    // Subtle divider below tab bar
    const int top_div_y = py + (ultra_compact ? 74 : (compact_h ? 78 : 104));
    ui.fill(px + 24, top_div_y, pw - 48, 1, kHairline);

    // Section heading inside Guide
    const char *tab_title = sh.guide_tab == guide_tab::kAchievements
                                ? T("Achievements")
                                : (sh.guide_tab == guide_tab::kFriends ? T("Friends") : T("Guide"));
    const int heading_y = py + (ultra_compact ? 80 : (compact_h ? 88 : 124));
    ui.text_raw(tab_title, px + 28, heading_y, ultra_compact ? kTypeTitle : kTypeSection, kText, Weight::Bold);

    const int bottom_div_y = gl.bottom_div_y;
    const int list_top_y = gl.list_top_y;
    const MotionTier shimmer_tier = (t > 0.0) ? tier : MotionTier::Minimal;
    if (sh.guide_tab == guide_tab::kAchievements) {
        draw_achievements_list_impl(ui, sh.social, rx, list_top_y, inner_w,
                                    bottom_div_y - (list_top_y + 10), t, shimmer_tier);
    } else if (sh.guide_tab == guide_tab::kFriends) {
        draw_friends_list_impl(ui, sh.social, rx, list_top_y, inner_w,
                               bottom_div_y - (list_top_y + 10), t, shimmer_tier);
    } else {
        int ry = list_top_y - gl.scroll_y;
        const int row_gap = gl.row_gap;
        const int row_w = gl.scrollable ? (inner_w - 10) : inner_w;
        auto hover_row = [&](int id, int y, int h) -> bool {
            return gl.scrollable ? hover_clipped(ui, id, rx, y, row_w, h, list_top_y, gl.clip_bottom)
                                 : ui.hover(id, rx, y, row_w, h);
        };
        auto row_visible = [&](int y, int h) -> bool {
            return !gl.scrollable || (y + h > list_top_y && y < gl.clip_bottom);
        };

        {
            std::optional<ScopedClipRect> clip;
            if (gl.scrollable) {
                clip.emplace(ui, px, list_top_y, pw, gl.avail_h);
            }

            // Compact profile row (keeps guide_focus::kProfile reachable and clean)
            {
                const int rh = gl.profile_h;
                if (row_visible(ry, rh)) {
                    const bool f = !sh.social.tab_bar_focused && sh.overlay_focus == guide_focus::kProfile;
                    const bool hov = hover_row(hit::kGuideProfile, ry, rh);
                    ds::action_row(ui, rx, ry, row_w, rh, kRadiusTile, f, hov);
                    const int av = ultra_compact ? 32 : (compact_h ? 36 : 44);
                    const int ax = rx + 14;
                    const int ay = ry + (rh - av) / 2;
                    if (sh.avatar) {
                        ui.image_cover(sh.avatar, ax, ay, av, av);
                    } else {
                        ui.rounded(ax, ay, av, av, av / 2, kAvatarBackdrop);
                        ui.icon(Icon::User, ax + av / 2, ay + av / 2, compact_h ? 22 : 26, kText);
                    }
                    const OwnPresenceStyle presence = own_presence_style(ui, sh.own_presence);
                    if (presence.show_dot) {
                        ui.rounded(ax + av - 11, ay + av - 11, 12, 12, 6, f ? kGlassButtonHover : kCard);
                        ui.rounded(ax + av - 9, ay + av - 9, 8, 8, 4, presence.dot_color);
                    }
                    const int text_max_w = row_w - av - 84;
                    fit_optional(ui, sh.gamertag, "Player", ax + av + 14,
                                 ry + (ultra_compact ? 3 : (compact_h ? 6 : 12)), kTypeMeta, 14,
                                 text_max_w, kText, Weight::Bold);
                    fit_text(ui, T(presence.label), ax + av + 14,
                             ry + (ultra_compact ? 24 : (compact_h ? 30 : 40)), kTypeCaption, 12,
                             text_max_w, presence.text_color, Weight::Regular);
                    ui.icon(Icon::ChevronRight, rx + row_w - 28, ry + rh / 2, 22, muted_color(ui));
                }
                ry += rh + row_gap;
            }

            // Last played quick-launch card when available
            if (sh.has_last_played) {
                const int lh = gl.last_played_h;
                if (row_visible(ry, lh)) {
                    const bool f_last = ds::show_focus_ring(
                        ui, !sh.social.tab_bar_focused && sh.overlay_focus == guide_focus::kLastPlayed);
                    const bool hov_last = hover_row(hit::kGuidePlay, ry, lh);
                    const Color lcard = f_last ? kGlassButtonHover : (hov_last ? kSurfaceRaised : kCard);
                    ui.rounded(rx, ry, row_w, lh, kRadiusTile, lcard);
                    const int asz = ultra_compact ? 38 : (compact_h ? 44 : 68);
                    const int pad_lp = (lh - asz) / 2;
                    art_rounded(ui, sh.last_played.art, rx + 12, ry + pad_lp, asz, asz, 10, lcard, Icon::Cloud);
                    const int tx = rx + 12 + asz + 14;
                    const int tw = row_w - (tx - rx) - 44;
                    ui.text(T("Last played"), tx, ry + (ultra_compact ? 4 : (compact_h ? 8 : 16)),
                            kTypeCaption, muted_color(ui), Weight::Regular);
                    const std::string lp_name =
                        sh.last_played.name.empty() ? std::string(T("Cloud game")) : sh.last_played.name;
                    fit_text_raw(ui, lp_name, tx, ry + (ultra_compact ? 25 : (compact_h ? 32 : 44)),
                                 kTypeMeta, 14, tw, kText, Weight::Bold);
                    ui.icon(Icon::ChevronRight, rx + row_w - 28, ry + lh / 2, 22, muted_color(ui));
                    if (f_last) ds::focus_ring(ui, rx, ry, row_w, lh, kRadiusTile, 1.0f, kFocusRing);
                }
                ry += lh + row_gap;
            }

            // Primary navigation rows (dynamically fitted; scrolls cleanly on short viewports).
            struct NavRow {
                Icon icon;
                const char *label;
                int focus;
                int hit_id;
            };
            const NavRow navs[5] = {
                {Icon::Home, "Home", guide_focus::kHome, hit::kGuideRowBase + 0},
                {Icon::Library, "My library", guide_focus::kLibrary, hit::kGuideRowBase + 1},
                {Icon::Console, "My consoles", guide_focus::kConsoles, hit::kGuideRowBase + 2},
                {Icon::Clock, "Recently played", guide_focus::kRecent, hit::kGuideRowBase + 3},
                {Icon::Search, "Search", guide_focus::kSearch, hit::kGuideRowBase + 4},
            };
            const int row_h = gl.nav_h;
            for (const auto &row : navs) {
                if (row_visible(ry, row_h)) {
                    const bool f = !sh.social.tab_bar_focused && sh.overlay_focus == row.focus;
                    const bool hov = hover_row(row.hit_id, ry, row_h);
                    ds::action_row(ui, rx, ry, row_w, row_h, kRadiusTile, f, hov);
                    ui.icon(row.icon, rx + 34, ry + row_h / 2, compact_h ? 24 : 28, kText);
                    fit_text(ui, T(row.label), rx + 64, vcenter(ui, ry, row_h, kTypeMeta, Weight::Bold),
                             kTypeMeta, 15, row_w - 110, kText, Weight::Bold);
                    ui.icon(Icon::ChevronRight, rx + row_w - 28, ry + row_h / 2, 22, muted_color(ui));
                }
                ry += row_h + row_gap;
            }
        }
        if (gl.scrollable) {
            draw_slim_scrollbar(ui, px + pw - 10, list_top_y, gl.avail_h, gl.avail_h, gl.content_h,
                                gl.scroll_y);
        }
    }

    // Bottom quick-action dock (exact TV coordinates when pw==520 && !compact_h; proportional otherwise).
    ui.fill(px + 24, bottom_div_y, pw - 48, 1, kHairline);
    struct BarItem {
        Icon icon;
        int focus;
        int hit_id;
    };
    const BarItem bars[4] = {
        {Icon::Controller, guide_focus::kControllers, hit::kGuideControllers},
        {Icon::Settings, guide_focus::kSettings, hit::kGuideSettings},
        {Icon::SignOut, guide_focus::kSignOut, hit::kGuideSignOut},
        {Icon::Power, guide_focus::kQuit, hit::kGuideQuit},
    };
    const bool exact_tv = (pw == kGuideW && !compact_h);
    const int dock_gap = exact_tv ? 20 : 12;
    const int fw = exact_tv ? 96 : (inner_w - 3 * dock_gap) / 4;
    const int fh = ultra_compact ? 46 : (compact_h ? 52 : 64);
    const int fy = bottom_div_y + ((py + ph - bottom_div_y) - fh) / 2;
    for (int i = 0; i < 4; i++) {
        const int fx = exact_tv ? (px + 36 + i * 116) : (rx + i * (fw + dock_gap));
        const bool f = ds::show_focus_ring(
            ui, sh.guide_tab == guide_tab::kPrimary && !sh.social.tab_bar_focused &&
                    sh.overlay_focus == bars[i].focus);
        const bool hov = ui.hover(bars[i].hit_id, fx, fy, fw, fh);
        const bool danger = bars[i].focus == guide_focus::kSignOut || bars[i].focus == guide_focus::kQuit;
        ui.rounded(fx, fy, fw, fh, kRadiusIcon,
                   f ? kGlassButtonHover : (hov ? kSurfaceRaised : kCard));
        ui.icon(bars[i].icon, fx + fw / 2, fy + fh / 2, compact_h ? 24 : 28,
                danger && (f || hov) ? kDanger : kText);
        if (f) ds::focus_ring(ui, fx, fy, fw, fh, kRadiusIcon, 1.0f, kFocusRing);
    }
}

void draw_profile_overlay(Ui &ui, const Shell &sh, bool interactive, float progress = 1.0f) {
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const float p = motion::clamp01(progress);
    if (interactive) ds::sheet_scrim(ui, p, 158);

    // Exact floating 480x1048 right-anchored sheet on TV; clamped cleanly on smaller displays.
    const int pw = std::min(kProfileW, W - safe.left - safe.right - 2 * kProfileRight);
    const int ph = H - safe.top - safe.bottom - 2 * kProfileTop;
    const bool compact_h = ph < 820;
    const int slide_x = static_cast<int>(std::lround((1.0f - p) * 500.0f));
    const int px = W - safe.right - kProfileRight - pw + slide_x;
    const int py = safe.top + kProfileTop;
    const int cx = px + pw / 2;

    if (interactive) ui.hover(hit::kProfileDismiss, 0, 0, W, H);
    ds::sheet_panel(ui, px, py, pw, ph, kRadiusDialog, kElevation2Translucent, 180, kGlassBorderBright);
    if (interactive) ui.hover(hit::kProfilePanel, px, py, pw, ph);

    // Subtle top ambient green sheen inside Profile Sheet
    ui.radial_wash(px, py, pw, compact_h ? 220 : 340, 0.50f, 0.15f, 0.65f, 0.72f, Color{0, 135, 70, 72});

    // Top-right Close X
    const int cs = 48;
    const int close_x = px + pw - 72;
    const int close_y = py + (compact_h ? 18 : 28);
    const bool hov_close = interactive && ui.hover(hit::kProfileClose, close_x, close_y, cs, cs);
    if (hov_close) ui.rounded(close_x, close_y, cs, cs, kRadiusPill, kGlassButtonHover);
    ui.icon(Icon::Close, close_x + cs / 2, close_y + cs / 2, 24, hov_close ? kText : muted_color(ui));

    const auto rows =
        application::build_profile_rows(sh.other_accounts.size(), sh.can_add_account);
    const int other_n = static_cast<int>(sh.other_accounts.size());
    const bool has_others = other_n > 0;
    const int focus = rows.empty() ? 0 : std::clamp(sh.overlay_focus, 0, static_cast<int>(rows.size()) - 1);
    const auto win = application::profile_switch_account_window(
        focus, sh.profile_account_scroll, other_n, application::kProfileMaxVisibleSwitchAccounts);
    const int vis_accts = has_others ? std::max(0, win.end - win.start) : 0;
    int focused_visual_idx = -1;
    if (has_others && focus >= win.start && focus < win.end) {
        focused_visual_idx = focus - win.start;
    } else if (focus >= other_n) {
        focused_visual_idx = vis_accts + (focus - other_n);
    }
    const ProfileRowsLayout pl =
        compute_profile_rows_layout(py, ph, vis_accts, sh.can_add_account, focused_visual_idx);
    const bool tight_multi = pl.tight_multi;
    const bool ultra_compact = pl.ultra_compact;
    const int av = ultra_compact ? 42 : (tight_multi ? 54 : (compact_h ? 60 : 84));
    const int ax = cx - av / 2;
    const int ay = py + (ultra_compact ? 12 : (tight_multi ? 16 : (compact_h ? 20 : 44)));
    if (sh.avatar) {
        ui.image_cover(sh.avatar, ax, ay, av, av);
    } else {
        ui.rounded(ax, ay, av, av, av / 2, kAvatarBackdrop);
        ui.icon(Icon::User, cx, ay + av / 2, ultra_compact ? 24 : (tight_multi ? 30 : (compact_h ? 34 : 48)), kText);
    }
    const OwnPresenceStyle presence = own_presence_style(ui, sh.own_presence);
    if (presence.show_dot) {
        ui.rounded(ax + av - 18, ay + av - 18, 18, 18, 9, kElevation2);
        ui.rounded(ax + av - 14, ay + av - 14, 10, 10, 5, presence.dot_color);
    }

    // Centered Gamertag
    fit_optional(ui, sh.gamertag, "Player", cx,
                 py + (ultra_compact ? 58 : (tight_multi ? 76 : (compact_h ? 86 : 142))),
                 ultra_compact ? kTypeMeta : (compact_h ? kTypeTitle : kTypeSection), 16, pw - 56, kText,
                 Weight::Bold, Align::Center);

    // Centered status pill (expands up to sheet inner width for long translations)
    const std::string status_text = T(presence.label);
    const int max_pill_w = pw - 56;
    const int pill_w = std::clamp(ui.measure_raw(status_text, kTypeCaption, Weight::Bold) + 40, 200, max_pill_w);
    const int pill_h = ultra_compact ? 26 : (tight_multi ? 28 : (compact_h ? 30 : 34));
    const int pill_x = cx - pill_w / 2;
    const int pill_y = py + (ultra_compact ? 88 : (tight_multi ? 110 : (compact_h ? 124 : 188)));
    ui.rounded(pill_x, pill_y, pill_w, pill_h, kRadiusPill, presence.pill_bg);
    ui.rounded_outline(pill_x, pill_y, pill_w, pill_h, kRadiusPill, 1, presence.pill_border);
    fit_text_raw(ui, status_text, cx, vcenter(ui, pill_y, pill_h, kTypeCaption, Weight::Bold),
                 kTypeCaption, 13, pill_w - 28, presence.text_color, Weight::Bold, Align::Center);

    // Optional gamerscore sum from loaded achievements (or display_name)
    if (!compact_h) {
        int total_gs = 0;
        for (const auto &a : sh.social.achievements) total_gs += std::max(0, a.current_score);
        if (total_gs > 0) {
            ui.text_raw(std::to_string(total_gs) + " G", cx, py + 232, kTypeMeta, muted_color(ui),
                        Weight::Bold, Align::Center);
        } else if (!sh.display_name.empty() && sh.display_name != sh.gamertag) {
            fit_text_raw(ui, sh.display_name, cx, py + 232, kTypeMeta, 15, pw - 56, muted_color(ui),
                         Weight::Regular, Align::Center);
        }
    }

    const int div_y = pl.div_y;
    ui.fill(px + 28, div_y, pw - 56, 1, kHairline);

    const int rx = px + kProfileRowInset;
    const int rw = pw - 2 * kProfileRowInset - (pl.scrollable ? 10 : 0);
    const int row_gap = pl.row_gap;
    const int row_h = pl.row_h;
    int ry = pl.list_top - pl.scroll_y;
    auto hover_prow = [&](int id, int x, int y, int w, int h) -> bool {
        if (!interactive) return false;
        return pl.scrollable ? hover_clipped(ui, id, x, y, w, h, pl.list_top, pl.list_bottom)
                             : ui.hover(id, x, y, w, h);
    };
    auto prow_visible = [&](int y, int h) -> bool {
        return !pl.scrollable || (y + h > pl.list_top && y < pl.list_bottom);
    };

    {
        std::optional<ScopedClipRect> clip;
        if (pl.scrollable) {
            clip.emplace(ui, px, pl.list_top, pw, pl.avail_h);
        }

        // Household Account Switcher section (2-click switching from Home -> Profile -> account).
        if (has_others) {
            if (prow_visible(ry, pl.switch_header_h)) {
                fit_text(ui, T("Switch account"), rx + 4, ry, kTypeCaption, 13, rw - 8, muted_color(ui),
                         Weight::Bold);
            }
            ry += pl.switch_header_h;
            const bool show_scroll = other_n > application::kProfileMaxVisibleSwitchAccounts;
            const int acct_w = show_scroll ? rw - 16 : rw;
            const int list_top_acct = ry;
            for (int idx = win.start; idx < win.end; ++idx) {
                if (prow_visible(ry, row_h)) {
                    const auto &acct = sh.other_accounts[static_cast<size_t>(idx)];
                    const application::ProfileRowItem item{application::ProfileRowKind::SwitchAccount, idx};
                    const bool f = focus == idx;
                    const bool hov = hover_prow(profile_hit_for_item(item), rx, ry, acct_w, row_h);
                    if (interactive) ds::action_row(ui, rx, ry, acct_w, row_h, kRadiusTile, f, hov);
                    else ui.rounded(rx, ry, acct_w, row_h, kRadiusTile, kCard);

                    const int av_sm = ultra_compact ? 30 : 36;
                    const int av_x = rx + 14;
                    const int av_y = ry + (row_h - av_sm) / 2;
                    ui.rounded(av_x, av_y, av_sm, av_sm, av_sm / 2, kAvatarBackdrop);
                    ui.icon(Icon::User, av_x + av_sm / 2, av_y + av_sm / 2, ultra_compact ? 18 : 22, kText);

                    const std::string &label = !acct.gamertag.empty()
                                                   ? acct.gamertag
                                                   : (!acct.display_name.empty() ? acct.display_name
                                                                                 : std::string(T("Player")));
                    fit_text_raw(ui, label, rx + 62, vcenter(ui, ry, row_h, kTypeMeta, Weight::Bold), kTypeMeta,
                                 15, acct_w - 102, kText, Weight::Bold);
                    ui.icon(Icon::ChevronRight, rx + acct_w - 24, ry + row_h / 2, 20, muted_color(ui));
                }
                ry += row_h + row_gap;
            }
            if (show_scroll && win.end > win.start) {
                const int sw = 4;
                const int sx = rx + rw - sw;
                const int vis = win.end - win.start;
                const int track_h = std::max(40, vis * (row_h + row_gap) - row_gap);
                const int max_scroll = std::max(1, other_n - vis);
                const int thumb_h = std::max(28, track_h * vis / other_n);
                const int thumb_y = list_top_acct + (track_h - thumb_h) * win.start / max_scroll;
                ui.rounded(sx, list_top_acct, sw, track_h, sw / 2, alpha(kSurfaceHigh, 180));
                ui.rounded(sx, thumb_y, sw, thumb_h, sw / 2, muted_color(ui));
            }
        }

        if (sh.can_add_account) {
            if (prow_visible(ry, row_h)) {
                const application::ProfileRowItem add_item{application::ProfileRowKind::AddAccount, -1};
                const int add_idx = application::find_profile_row_index(rows, application::ProfileRowKind::AddAccount);
                const bool f = focus == add_idx;
                const bool hov = hover_prow(profile_hit_for_item(add_item), rx, ry, rw, row_h);
                if (interactive) ds::action_row(ui, rx, ry, rw, row_h, kRadiusTile, f, hov);
                else ui.rounded(rx, ry, rw, row_h, kRadiusTile, kCard);
                ui.icon(Icon::Plus, rx + 32, ry + row_h / 2, 24, kAccentHighlight);
                fit_text(ui, T("Add account"), rx + 62, vcenter(ui, ry, row_h, kTypeMeta, Weight::Bold),
                         kTypeMeta, 15, rw - 102, kText, Weight::Bold);
                ui.icon(Icon::ChevronRight, rx + rw - 24, ry + row_h / 2, 20, muted_color(ui));
            }
            ry += row_h + row_gap;
        }

        if (has_others || sh.can_add_account) {
            if (prow_visible(ry, pl.divider_step)) {
                ui.fill(px + 28, ry + 3, pw - 56, 1, kHairline);
            }
            ry += pl.divider_step;
        }

        struct ActionSpec {
            application::ProfileRowKind kind;
            Icon icon;
            const char *label;
            bool danger;
        };
        std::vector<ActionSpec> actions;
        actions.reserve(5);
        actions.push_back({application::ProfileRowKind::Consoles, Icon::Console, "My consoles", false});
        actions.push_back({application::ProfileRowKind::Controllers, Icon::Controller, "Controllers", false});
        actions.push_back({application::ProfileRowKind::Settings, Icon::Settings, "Settings", false});
        actions.push_back({application::ProfileRowKind::Search, Icon::Search, "Search", false});
        actions.push_back(
            {application::ProfileRowKind::SignOut, Icon::SignOut, has_others ? "Remove account" : "Sign out", true});
        for (const auto &act : actions) {
            if (prow_visible(ry, row_h)) {
                const application::ProfileRowItem item{act.kind, -1};
                const int row_idx = application::find_profile_row_index(rows, act.kind);
                const bool f = focus == row_idx;
                const bool hov = hover_prow(profile_hit_for_item(item), rx, ry, rw, row_h);
                if (interactive) ds::action_row(ui, rx, ry, rw, row_h, kRadiusTile, f, hov);
                else ui.rounded(rx, ry, rw, row_h, kRadiusTile, kCard);
                const Color ic_col = act.danger ? kDanger : kText;
                ui.icon(act.icon, rx + 32, ry + row_h / 2, 24, ic_col);
                fit_text(ui, T(act.label), rx + 62, vcenter(ui, ry, row_h, kTypeMeta, Weight::Bold),
                         kTypeMeta, 15, rw - 102, kText, Weight::Bold);
                ui.icon(Icon::ChevronRight, rx + rw - 24, ry + row_h / 2, 20, muted_color(ui));
            }
            ry += row_h + row_gap;
        }
    }
    if (pl.scrollable) {
        draw_slim_scrollbar(ui, px + pw - 10, pl.list_top, pl.avail_h, pl.avail_h, pl.content_h, pl.scroll_y);
    }
}

void quit_confirm_modal(Ui &ui, int focus, bool active_session) {
    const char *body = active_session ? "This ends your stream and closes the app."
                                      : "Close OpenXCloud and return to your TV.";
    draw_confirm_modal(ui, "Quit app?", body, "Quit", focus, Icon::Power, true);
}

void draw_shell_overlay(Ui &ui, const Shell &sh, double t, float overlay_progress, MotionTier tier) {
    if (sh.confirm != kConfirmNone) {
        if (sh.overlay == Overlay::Profile) {
            ui.set_hover_enabled(false);
            draw_profile_overlay(ui, sh, false, 1.0f);
            ui.set_hover_enabled(true);
        } else if (sh.overlay == Overlay::Guide) {
            ui.set_hover_enabled(false);
            draw_guide_overlay(ui, sh, t, 1.0f, tier);
            ui.set_hover_enabled(true);
        }
        if (sh.confirm == kConfirmQuit) {
            quit_confirm_modal(ui, sh.dialog_focus, sh.confirm_session);
        } else if (!sh.other_accounts.empty()) {
            draw_confirm_modal(ui, "Remove account?",
                               "This TV will remove this account and switch to another saved account.",
                               "Remove", sh.dialog_focus, Icon::SignOut, true);
        } else {
            draw_confirm_modal(ui, "Sign out?", "This TV will forget your account.", "Sign out", sh.dialog_focus,
                               Icon::SignOut, true);
        }
        return;
    }
    if (sh.overlay == Overlay::Guide) {
        draw_guide_overlay(ui, sh, t, overlay_progress, tier);
    } else if (sh.overlay == Overlay::Profile) {
        draw_profile_overlay(ui, sh, true, overlay_progress);
    }
}

// Persistent Top Shell Header (plus bottom tab bar on PhonePortrait).
// At LayoutMode::Tv (W=1920, safe={0,0,0,0}), positions match the TV reference 1:1.
void draw_header(Ui &ui, const Shell &sh, int active_nav) {
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const ShellChromeMetrics cm = shell_chrome_metrics(ui);
    const int hy = cm.top_bar_y;
    const int hbtn = cm.top_btn_h;

    int online_friends = 0;
    for (const auto &fr : sh.social.friends)
        if (fr.online) online_friends++;
    const int badge_count = sh.unread_notifications > 0 ? sh.unread_notifications : online_friends;
    const bool show_badge = badge_count > 0;

    auto draw_avatar_pill = [&](int ax) {
        const bool f_profile = ds::show_focus_ring(ui, sh.header_focused && sh.header_cursor == shell_focus::kProfile);
        const bool hov_profile = ui.hover(hit::kHeaderProfile, ax, hy, hbtn, hbtn);
        if (f_profile) {
            ui.rounded(ax, hy, hbtn, hbtn, kRadiusPill, kGlassButtonFocus);
        } else if (hov_profile || sh.overlay == Overlay::Profile) {
            ui.rounded(ax, hy, hbtn, hbtn, kRadiusPill, kGlassButtonHover);
        } else if (mode == LayoutMode::PhonePortrait) {
            ui.rounded(ax, hy, hbtn, hbtn, kRadiusPill, Color{36, 40, 46, 175});
            ui.rounded_outline(ax, hy, hbtn, hbtn, kRadiusPill, 1, Color{255, 255, 255, 24});
        }
        const int av_sz = mode == LayoutMode::PhonePortrait ? 34 : (mode == LayoutMode::PhoneLandscape ? 30 : 32);
        const int av_x = ax + (hbtn - av_sz) / 2;
        const int av_y = hy + (hbtn - av_sz) / 2;
        ui.rounded(av_x, av_y, av_sz, av_sz, av_sz / 2, kAvatarBackdrop);
        if (sh.avatar) {
            ui.image_cover(sh.avatar, av_x, av_y, av_sz, av_sz);
        } else {
            ui.icon(Icon::User, av_x + av_sz / 2, av_y + av_sz / 2,
                    mode == LayoutMode::PhonePortrait ? 20 : 24, muted_color(ui));
        }
        const OwnPresenceStyle presence = own_presence_style(ui, sh.own_presence);
        if (!sh.gamertag.empty() && presence.show_dot) {
            ui.rounded(av_x + av_sz - 9, av_y + av_sz - 9, 10, 10, 5, kStage);
            ui.rounded(av_x + av_sz - 7, av_y + av_sz - 7, 7, 7, 4, presence.dot_color);
        }
        if (f_profile) ds::focus_ring(ui, ax, hy, hbtn, hbtn, kRadiusPill, 1.0f, kFocusRing);
    };

    if (mode == LayoutMode::PhonePortrait) {
        // Sleek native mobile top bar (56px touch buttons) + frosted bottom tab bar (72px + safe.bottom).
        const int left_x = safe.left + cm.margin_x;
        const int right_edge = W - safe.right - cm.margin_x;
        const int mobile_brand = 32;
        if (sh.show_back_button) {
            const std::string back_lbl = T("Back");
            const int tw = ui.measure_raw(back_lbl, kTypeMeta, Weight::Bold);
            const int bw = std::clamp(tw + 60, 114, 176);
            const bool f_back = ds::show_focus_ring(ui, sh.header_focused && sh.header_cursor == shell_focus::kGuide);
            const bool hov_back = ui.hover(hit::kHeaderBack, left_x, hy, bw, hbtn);
            ui.rounded(left_x, hy, bw, hbtn, kRadiusPill,
                       f_back ? kGlassButtonFocus : (hov_back ? kGlassButtonHover : Color{36, 40, 46, 195}));
            ui.rounded_outline(left_x, hy, bw, hbtn, kRadiusPill, 1, Color{255, 255, 255, 32});
            ui.icon(Icon::ChevronLeft, left_x + 24, hy + hbtn / 2, 22, kText);
            fit_text_raw(ui, back_lbl, left_x + 42, vcenter(ui, hy, hbtn, kTypeMeta, Weight::Bold),
                         kTypeMeta, 15, bw - 56, kText, Weight::Bold);
            if (f_back) ds::focus_ring(ui, left_x, hy, bw, hbtn, kRadiusPill, 1.0f, kFocusRing);
        } else {
            const int gw = show_badge ? 104 : hbtn;
            const bool f_guide = ds::show_focus_ring(ui, sh.header_focused && sh.header_cursor == shell_focus::kGuide);
            const bool hov_guide = ui.hover(hit::kHeaderGuide, left_x, hy, gw, hbtn);
            if (f_guide) ui.rounded(left_x, hy, gw, hbtn, kRadiusPill, kGlassButtonFocus);
            else if (hov_guide) ui.rounded(left_x, hy, gw, hbtn, kRadiusPill, kGlassButtonHover);
            else if (sh.overlay == Overlay::Guide) ui.rounded(left_x, hy, gw, hbtn, kRadiusPill, kHeaderActivePill);
            else {
                ui.rounded(left_x, hy, gw, hbtn, kRadiusPill, Color{36, 40, 46, 175});
                ui.rounded_outline(left_x, hy, gw, hbtn, kRadiusPill, 1, Color{255, 255, 255, 24});
            }
            if (show_badge) {
                brand_mark(ui, left_x + 12, hy + (hbtn - mobile_brand) / 2, mobile_brand);
                ui.icon(Icon::Bell, left_x + 62, hy + hbtn / 2, 20, kText);
                ui.text_raw(std::to_string(badge_count), left_x + 78,
                            vcenter(ui, hy, hbtn, kTypeCaption, Weight::Bold), kTypeCaption, kText, Weight::Bold);
            } else {
                brand_mark(ui, left_x + (gw - mobile_brand) / 2, hy + (hbtn - mobile_brand) / 2, mobile_brand);
            }
            if (f_guide) ds::focus_ring(ui, left_x, hy, gw, hbtn, kRadiusPill, 1.0f, kFocusRing);
        }

        const int ax = right_edge - hbtn;
        const int search_x = ax - 10 - hbtn;
        const bool f_search = ds::show_focus_ring(ui, sh.header_focused && sh.header_cursor == shell_focus::kSearch);
        const bool hov_search = ui.hover(hit::kHeaderSearch, search_x, hy, hbtn, hbtn);
        if (f_search) ui.rounded(search_x, hy, hbtn, hbtn, kRadiusPill, kGlassButtonFocus);
        else if (hov_search) ui.rounded(search_x, hy, hbtn, hbtn, kRadiusPill, kGlassButtonHover);
        else if (active_nav == 4) {
            ui.rounded(search_x, hy, hbtn, hbtn, kRadiusPill, Color{0, 135, 70, 76});
            ui.rounded_outline(search_x, hy, hbtn, hbtn, kRadiusPill, 1, alpha(kBrandLime, 135));
        } else {
            ui.rounded(search_x, hy, hbtn, hbtn, kRadiusPill, Color{36, 40, 46, 175});
            ui.rounded_outline(search_x, hy, hbtn, hbtn, kRadiusPill, 1, Color{255, 255, 255, 24});
        }
        ui.icon(Icon::Search, search_x + hbtn / 2, hy + hbtn / 2, 24, active_nav == 4 ? kBrandLime : kText);
        if (f_search) ds::focus_ring(ui, search_x, hy, hbtn, hbtn, kRadiusPill, 1.0f, kFocusRing);
        draw_avatar_pill(ax);

        // Sleek frosted bottom navigation tab bar (72px + safe.bottom gesture clearance).
        const int bar_h = cm.bottom_bar_h;
        const int bar_y = H - safe.bottom - bar_h;
        ui.fill(0, bar_y, W, bar_h + safe.bottom, Color{16, 18, 21, 248});
        ui.fill(0, bar_y, W, 1, Color{255, 255, 255, 26});
        struct BottomTab {
            Icon icon;
            const char *label;
            int id;
            int cursor;
            bool active;
        };
        const BottomTab tabs[4] = {
            {Icon::Home, "Home", hit::kHeaderHome, shell_focus::kHome, active_nav == 1},
            {Icon::Library, "Library", hit::kHeaderLibrary, shell_focus::kLibrary, active_nav == 3},
            {Icon::Console, "Consoles", hit::kHeaderConsoles, shell_focus::kConsoles, active_nav == 2},
            {sh.pad_present ? Icon::Controller : Icon::ControllerDisconnected,
             "Controllers", hit::kHeaderControllers, shell_focus::kControllers, active_nav == 5},
        };
        const int usable_w = std::max(320, W - safe.left - safe.right);
        const int tab_w = usable_w / 4;
        for (int i = 0; i < 4; ++i) {
            const int tx = safe.left + i * tab_w;
            const int tcx = tx + tab_w / 2;
            const bool f = ds::show_focus_ring(ui, sh.header_focused && sh.header_cursor == tabs[i].cursor);
            const bool hov = ui.hover(tabs[i].id, tx, bar_y, tab_w, bar_h);
            if (tabs[i].active) {
                const int pw = 58, ph = 32;
                ui.rounded(tcx - pw / 2, bar_y + 8, pw, ph, ph / 2, Color{0, 135, 70, 74});
                ui.rounded_outline(tcx - pw / 2, bar_y + 8, pw, ph, ph / 2, 1, alpha(kBrandLime, 125));
            } else if (hov || f) {
                ui.rounded(tx + 8, bar_y + 6, tab_w - 16, bar_h - 12, kRadiusCard, kHeaderActivePill);
            }
            const Color ic = tabs[i].active ? kBrandLime : (hov ? kText : muted_color(ui));
            ui.icon(tabs[i].icon, tcx, bar_y + 24, 22, ic);
            fit_text(ui, T(tabs[i].label), tcx, bar_y + 44, 15, 12, tab_w - 10,
                     tabs[i].active ? kText : muted_color(ui),
                     tabs[i].active ? Weight::Bold : Weight::Regular, Align::Center);
            if (f) ds::focus_ring(ui, tx + 8, bar_y + 6, tab_w - 16, bar_h - 12, kRadiusCard, 1.0f, kFocusRing);
        }
        return;
    }

    const bool is_phone_land = (mode == LayoutMode::PhoneLandscape);
    const int brand_sz = is_phone_land ? 32 : kBrandMark;
    const int nav_icon_sz = is_phone_land ? 24 : kNavIcon;
    const int ctrl_icon_sz = is_phone_land ? 24 : kHeaderControllerIcon;

    // 1. Left Guide pill [safe.left+margin, hy, 65/123, hbtn] + optional portable Back pill.
    const int gx = safe.left + (mode == LayoutMode::Tv ? kHeaderGuideX : cm.margin_x);
    const int gw = show_badge ? (is_phone_land ? 102 : kHeaderGuideBadgeW) : hbtn;
    const bool f_guide = ds::show_focus_ring(ui, sh.header_focused && sh.header_cursor == shell_focus::kGuide);
    const bool hov_guide = ui.hover(hit::kHeaderGuide, gx, hy, gw, hbtn);
    if (f_guide) {
        ui.rounded(gx, hy, gw, hbtn, kRadiusPill, kGlassButtonFocus);
    } else if (hov_guide) {
        ui.rounded(gx, hy, gw, hbtn, kRadiusPill, kGlassButtonHover);
    } else if (sh.overlay == Overlay::Guide) {
        ui.rounded(gx, hy, gw, hbtn, kRadiusPill, kHeaderActivePill);
    }
    if (show_badge) {
        brand_mark(ui, gx + (is_phone_land ? 12 : 14), hy + (hbtn - brand_sz) / 2, brand_sz);
        ui.icon(Icon::Bell, gx + (is_phone_land ? 60 : (65 + 13)),
                hy + (mode == LayoutMode::Tv ? (20 + 13) : (hbtn / 2)), is_phone_land ? 20 : 26, kText);
        ui.text_raw(std::to_string(badge_count), gx + (is_phone_land ? 76 : 99),
                    vcenter(ui, hy, hbtn, is_phone_land ? kTypeCaption : kTypeMeta, Weight::Regular),
                    is_phone_land ? kTypeCaption : kTypeMeta, kText, Weight::Regular);
    } else {
        brand_mark(ui, gx + (gw - brand_sz) / 2, hy + (hbtn - brand_sz) / 2, brand_sz);
    }
    if (f_guide) ds::focus_ring(ui, gx, hy, gw, hbtn, kRadiusPill, 1.0f, kFocusRing);

    int left_end = gx + gw;
    if (sh.show_back_button) {
        const std::string back_lbl = T("Back");
        const int bx = gx + gw + (is_phone_land ? 10 : 12);
        const int back_fs = is_phone_land ? kTypeCaption : kTypeMeta;
        const int tw = ui.measure_raw(back_lbl, back_fs, Weight::Bold);
        const int bw = is_phone_land ? std::clamp(tw + 52, 102, 176) : std::clamp(tw + 68, 128, 220);
        const bool hov_back = ui.hover(hit::kHeaderBack, bx, hy, bw, hbtn);
        ui.rounded(bx, hy, bw, hbtn, kRadiusPill, hov_back ? kGlassButtonHover : kGlassButton);
        ui.rounded_outline(bx, hy, bw, hbtn, kRadiusPill, 1, kGlassBorderBright);
        ui.icon(Icon::ChevronLeft, bx + (is_phone_land ? 22 : 28), hy + hbtn / 2,
                is_phone_land ? 20 : 24, kText);
        fit_text_raw(ui, back_lbl, bx + (is_phone_land ? 38 : 48), vcenter(ui, hy, hbtn, back_fs, Weight::Bold),
                     back_fs, 13, bw - (is_phone_land ? 50 : 64), kText, Weight::Bold);
        left_end = bx + bw;
    }

    // 3. Right utility pills: exact 1620, 1693, 1767 at W=1920 TV with safe.right=0.
    const int right_edge = W - safe.right - cm.margin_x;
    const int r_step = (mode == LayoutMode::Tv) ? 74 : (hbtn + 10);
    const int ax = (mode == LayoutMode::Tv) ? (right_edge - 73) : (right_edge - hbtn);
    const int cbx = (mode == LayoutMode::Tv) ? (ax - 74) : (ax - r_step);
    const int rx_console = (mode == LayoutMode::Tv) ? (cbx - 73) : (cbx - r_step);

    // 2. Center navigation pills: exact 830, 927, 1025 at W=1920 TV; clamped on narrow screens.
    constexpr int c_count = 3;
    int c_step = (mode == LayoutMode::Tv) ? 97 : (hbtn + 14);
    int c_total_w = (c_count - 1) * c_step + hbtn;
    if (mode != LayoutMode::Tv) {
        const int gap_avail = rx_console - 12 - (left_end + 12);
        if (gap_avail > hbtn && c_total_w > gap_avail) {
            c_step = std::max(hbtn + 2, (gap_avail - hbtn) / std::max(1, c_count - 1));
            c_total_w = (c_count - 1) * c_step + hbtn;
        }
    }
    const int ideal_center_x0 = (mode == LayoutMode::Tv) ? (W / 2 - 130) : ((W - c_total_w) / 2);
    const int center_x0 = (mode == LayoutMode::Tv)
                              ? ideal_center_x0
                              : std::clamp(ideal_center_x0, left_end + 12,
                                           std::max(left_end + 12, rx_console - 12 - c_total_w));
    struct NavItem {
        Icon icon;
        int x;
        int id;
        int cursor;
        bool active;
    };
    const NavItem nav[3] = {
        {Icon::Home, center_x0, hit::kHeaderHome, shell_focus::kHome, active_nav == 1},
        {Icon::Library, center_x0 + c_step, hit::kHeaderLibrary, shell_focus::kLibrary, active_nav == 3},
        {Icon::Search, center_x0 + (mode == LayoutMode::Tv ? 195 : 2 * c_step), hit::kHeaderSearch, shell_focus::kSearch, active_nav == 4},
    };
    for (int i = 0; i < c_count; i++) {
        const int x = nav[i].x;
        const bool f = ds::show_focus_ring(ui, sh.header_focused && sh.header_cursor == nav[i].cursor);
        const bool hov = ui.hover(nav[i].id, x, hy, hbtn, hbtn);
        if (f) {
            ui.rounded(x, hy, hbtn, hbtn, kRadiusPill, kGlassButtonFocus);
        } else if (hov) {
            ui.rounded(x, hy, hbtn, hbtn, kRadiusPill, kGlassButtonHover);
        } else if (nav[i].active) {
            if (is_phone_land) {
                ui.rounded(x, hy, hbtn, hbtn, kRadiusPill, Color{0, 135, 70, 76});
                ui.rounded_outline(x, hy, hbtn, hbtn, kRadiusPill, 1, alpha(kBrandLime, 135));
            } else {
                ui.rounded(x, hy, hbtn, hbtn, kRadiusPill, kHeaderActivePill);
            }
        }
        ui.icon(nav[i].icon, x + hbtn / 2, hy + hbtn / 2, nav_icon_sz,
                (is_phone_land && nav[i].active) ? kBrandLime : kText);
        if (f) ds::focus_ring(ui, x, hy, hbtn, hbtn, kRadiusPill, 1.0f, kFocusRing);
    }

    const bool f_console = ds::show_focus_ring(ui, sh.header_focused && sh.header_cursor == shell_focus::kConsoles);
    const bool hov_console = ui.hover(hit::kHeaderConsoles, rx_console, hy, hbtn, hbtn);
    if (f_console) {
        ui.rounded(rx_console, hy, hbtn, hbtn, kRadiusPill, kGlassButtonFocus);
    } else if (hov_console) {
        ui.rounded(rx_console, hy, hbtn, hbtn, kRadiusPill, kGlassButtonHover);
    } else if (active_nav == 2) {
        if (is_phone_land) {
            ui.rounded(rx_console, hy, hbtn, hbtn, kRadiusPill, Color{0, 135, 70, 76});
            ui.rounded_outline(rx_console, hy, hbtn, hbtn, kRadiusPill, 1, alpha(kBrandLime, 135));
        } else {
            ui.rounded(rx_console, hy, hbtn, hbtn, kRadiusPill, kHeaderActivePill);
        }
    }
    ui.icon(Icon::Console, rx_console + hbtn / 2, hy + hbtn / 2, nav_icon_sz,
            (is_phone_land && active_nav == 2) ? kBrandLime : kText);
    if (f_console) ds::focus_ring(ui, rx_console, hy, hbtn, hbtn, kRadiusPill, 1.0f, kFocusRing);

    const bool f_ctrl = ds::show_focus_ring(ui, sh.header_focused && sh.header_cursor == shell_focus::kControllers);
    const bool hov_ctrl = ui.hover(hit::kHeaderControllers, cbx, hy, hbtn, hbtn);
    if (f_ctrl) {
        ui.rounded(cbx, hy, hbtn, hbtn, kRadiusPill, kGlassButtonFocus);
    } else if (hov_ctrl) {
        ui.rounded(cbx, hy, hbtn, hbtn, kRadiusPill, kGlassButtonHover);
    }
    ui.icon(sh.pad_present ? Icon::Controller : Icon::ControllerDisconnected,
            cbx + hbtn / 2, hy + hbtn / 2, ctrl_icon_sz, kText);
    if (f_ctrl) ds::focus_ring(ui, cbx, hy, hbtn, hbtn, kRadiusPill, 1.0f, kFocusRing);

    draw_avatar_pill(ax);
}

}  // namespace xs::screens
