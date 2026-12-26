// screens_shell
#include "adapters/ui/sdl/screens_internal.hpp"
#include "adapters/ui/sdl/design_system.hpp"
#include "adapters/ui/sdl/i18n.hpp"
#include "core/application/shell_focus.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// Confirmation modal and global shell overlays
// ---------------------------------------------------------------------------------------------

void draw_modal_dialog(Ui &ui, const ModalDialogSpec &spec, int focus, double t) {
    const int W = ui.width(), H = ui.height();
    const bool has_qr = !spec.qr_url.empty();
    const int w = has_qr ? std::max(kDialogW, scaled_even(700)) : kDialogW;
    const int max_text_w = w - 2 * kDialogPadX;
    const int title_gap = scaled(4);
    const auto title_lines = wrap_lines(ui, spec.title, kTypeModal, max_text_w, Weight::Bold);
    const auto body_lines = wrap_lines(ui, spec.body, kTypeBody, max_text_w, Weight::Regular);
    const int title_h = wrap_height(ui, title_lines, kTypeModal, title_gap, Weight::Bold);
    const int body_h = spec.body.empty() ? 0 : wrap_height(ui, body_lines, kTypeBody, title_gap, Weight::Regular);
    const int icon_size = has_qr ? scaled(34) : scaled(42);
    const int top_pad = has_qr ? scaled(26) : scaled(36);
    const int section_gap = has_qr ? scaled(10) : scaled(12);
    const int qr_sz = has_qr ? scaled(216) : 0;
    const int qr_url_gap = has_qr ? scaled(8) : 0;
    std::string short_url = spec.qr_url;
    for (const char *pfx : {"https://", "http://"})
        if (short_url.rfind(pfx, 0) == 0) short_url.erase(0, std::strlen(pfx));
    const int qr_url_h = has_qr ? ui.line_height(kTypeCaption, Weight::Regular) : 0;
    const auto qr_note_lines =
        (has_qr && !spec.qr_note.empty()) ? wrap_lines(ui, spec.qr_note, kTypeCaption, max_text_w, Weight::Regular)
                                          : WrappedLines{};
    const int qr_note_h = (qr_note_lines && !qr_note_lines->empty())
                              ? wrap_height(ui, qr_note_lines, kTypeCaption, scaled(2), Weight::Regular)
                              : 0;
    const int qr_block_h =
        has_qr ? (section_gap + qr_sz + qr_url_gap + qr_url_h + (qr_note_h > 0 ? scaled(6) + qr_note_h : 0)) : 0;
    const int before_buttons = has_qr ? scaled(18) : scaled(20);
    const int bottom_pad = has_qr ? scaled(24) : scaled(28);
    const int content_h = top_pad + icon_size + section_gap + title_h +
                          (spec.body.empty() ? 0 : section_gap + body_h) + qr_block_h + before_buttons +
                          kDialogButtonH + bottom_pad;
    int h = content_h;
    if (h & 1) h++;
    const int x = (W - w) / 2, y = (H - h) / 2;

    ui.fill(0, 0, W, H, kScrimHeavy);
    ds::sheet_panel(ui, x, y, w, h, kRadiusSheet, kSurface, 160);
    if (spec.spinner) ui.spinner(W / 2, y + top_pad + icon_size / 2, icon_size / 2, t, spec.icon_color);
    else ui.icon(spec.icon, W / 2, y + top_pad + icon_size / 2, icon_size, spec.icon_color);
    const int title_y = y + top_pad + icon_size + section_gap;
    draw_text_lines(ui, title_lines, W / 2, title_y, kTypeModal, title_gap, kText, Weight::Bold, Align::Center);
    int cursor_y = title_y + title_h;
    if (!spec.body.empty()) {
        const int body_y = cursor_y + section_gap;
        draw_text_lines(ui, body_lines, W / 2, body_y, kTypeBody, title_gap, muted_color(ui), Weight::Regular,
                        Align::Center);
        cursor_y = body_y + body_h;
    }
    if (has_qr) {
        const int qr_x = W / 2 - qr_sz / 2;
        const int qr_y = cursor_y + section_gap;
        if (!ui.qr(spec.qr_url, qr_x, qr_y, qr_sz)) {
            ui.rounded(qr_x, qr_y, qr_sz, qr_sz, kRadiusTile, kBase);
            ui.text(T("QR unavailable"), W / 2, vcenter(ui, qr_y, qr_sz, kTypeSmall, Weight::Regular),
                    kTypeSmall, muted_color(ui), Weight::Regular, Align::Center);
        }
        const int url_y = qr_y + qr_sz + qr_url_gap;
        fit_text_raw(ui, short_url, W / 2, url_y, kTypeCaption, scaled(12), max_text_w, muted_color(ui),
                     Weight::Regular, Align::Center);
        if (qr_note_h > 0) {
            draw_text_lines(ui, qr_note_lines, W / 2, url_y + qr_url_h + scaled(6), kTypeCaption, scaled(2),
                            kTextSoft, Weight::Regular, Align::Center);
        }
    }
    const int bw = has_qr ? std::max(kDialogButtonW, scaled_even(288)) : kDialogButtonW;
    const int bh = kDialogButtonH, by = y + h - bottom_pad - bh;
    const bool two = !spec.secondary.empty();
    const int bx1 = two ? W / 2 - kDialogButtonGap / 2 - bw : W / 2 - bw / 2;
    auto draw_button_label = [&](const std::string &label, int bx, Color color) {
        const int pad = scaled(20);
        int fs = kTypeCard;
        WrappedLines lines;
        if (ui.measure(label, fs, Weight::Bold) <= bw - 2 * pad) {
            lines = std::make_shared<const std::vector<std::string>>(1, label);
        } else {
            fs = kTypeSmall;
            lines = wrap_lines(ui, label, fs, bw - 2 * pad, Weight::Bold);
            if (lines->size() > 2 || wrap_height(ui, lines, fs, scaled(1), Weight::Bold) > bh - scaled(8)) {
                fs = kTypeCaption;
                lines = wrap_lines(ui, label, fs, bw - 2 * pad, Weight::Bold);
            }
        }
        const int gap = scaled(1);
        const int text_h = wrap_height(ui, lines, fs, gap, Weight::Bold);
        draw_text_lines(ui, lines, bx + bw / 2, by + (bh - text_h) / 2, fs, gap, color, Weight::Bold,
                        Align::Center);
    };
    const bool hov_ok = ui.hover(hit::kDialogConfirm, bx1, by, bw, bh);
    const bool f_ok = !two || focus == 0;
    const Color ok_bg_focus = spec.primary_danger ? kDanger : kAccentCtaHover;
    if (f_ok) {
        ui.rounded(bx1, by, bw, bh, kRadiusCard, ok_bg_focus);
        ds::focus_ring(ui, bx1, by, bw, bh, kRadiusCard, 1.0f, kFocusRing);
    } else {
        ds::glass_surface(ui, bx1, by, bw, bh, kRadiusCard, false, hov_ok);
    }
    draw_button_label(spec.primary, bx1, f_ok ? kAccentCtaInk : kText);
    if (two) {
        const int bx2 = W / 2 + kDialogButtonGap / 2;
        const bool hov_cancel = ui.hover(hit::kDialogCancel, bx2, by, bw, bh);
        const bool f_cancel = focus == 1;
        ds::glass_surface(ui, bx2, by, bw, bh, kRadiusCard, f_cancel, hov_cancel);
        draw_button_label(spec.secondary, bx2, kText);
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
    spec.icon_color = danger ? kDangerText : kAccent;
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
    return Icon::Console;
}


PowerInfo pretty_power(const Ui &ui, ConsoleStatus status) {
    if (status == ConsoleStatus::Online) return {T("Online"), kOnline};
    if (status == ConsoleStatus::Standby) return {T("Standby"), kWarning};
    return {T("Offline"), muted_color(ui)};
}

namespace {
constexpr int kGuideAchCardH = 108;
constexpr int kGuideAchGap = 12;
constexpr int kGuideFriendRowH = 76;
constexpr int kGuideFriendGap = 10;
constexpr int kGuideContentY = kGuideCardY + kGuideCardH + 24;  // 261
}  // namespace

int guide_social_visible_rows(int tab, int screen_h, bool in_stream) {
    (void)in_stream;
    const int content_y = kGuideContentY;
    const int list_h = std::max(1, (screen_h - kGuidePad) - content_y);
    if (tab == guide_tab::kAchievements)
        return application::social_visible_rows(list_h, kGuideAchCardH, kGuideAchGap);
    if (tab == guide_tab::kFriends)
        return application::social_visible_rows(list_h, kGuideFriendRowH, kGuideFriendGap);
    return 1;
}

void status_dot(Ui &ui, Color c, int cx, int cy, int r) {
    ui.rounded(cx - r, cy - r, r * 2, r * 2, r, c);
}

void draw_guide_tabs(Ui &ui, int x, int y, int w, int active_tab, bool bar_focused,
                     const char *first_label, int hit_base, bool in_stream,
                     int close_hit_id, int profile_hit_id) {
    (void)first_label;
    const int btn = kGuideTabBtn;   // 65x65
    const int close_s = kGuideCloseBtn;  // 63x63
    const int gap = 12;
    const Icon icons[4] = {in_stream ? Icon::Play : Icon::Home, Icon::Trophy, Icon::Users, Icon::User};
    for (int i = 0; i < 4; i++) {
        if (i == 3 && profile_hit_id == 0) continue;
        const int tx = x + i * (btn + gap);
        const bool is_tab = i < 3;
        const int hit_id = is_tab ? (hit_base + i) : profile_hit_id;
        const bool sel = is_tab && active_tab == i;
        const bool focused = sel && bar_focused;
        const bool hov = ui.hover(hit_id, tx, y, btn, btn);
        if (focused) {
            ui.rounded(tx, y, btn, btn, kRadiusIcon, kGlassButtonFocus);
            ds::focus_ring(ui, tx, y, btn, btn, kRadiusIcon, 1.0f, kFocusRing);
        } else if (sel) {
            ui.rounded(tx, y, btn, btn, kRadiusIcon, Color{255, 255, 255, 24});
            ui.rounded(tx + 18, y + btn - 6, btn - 36, 3, 2, kBrandLime);
        } else if (hov) {
            ui.rounded(tx, y, btn, btn, kRadiusIcon, kGlassButtonHover);
        }
        const Color ic = (focused || sel || hov) ? kText : kTextMuted;
        ui.icon(icons[i], tx + btn / 2, y + btn / 2, 28, ic);
    }
    if (close_hit_id != 0) {
        const int cx = x + w - close_s;
        const int cy = y + (btn - close_s) / 2;
        const bool hov_close = ui.hover(close_hit_id, cx, cy, close_s, close_s);
        ui.rounded(cx, cy, close_s, close_s, kRadiusIcon, hov_close ? kGlassButtonHover : Color{255, 255, 255, 10});
        ui.icon(Icon::Close, cx + close_s / 2, cy + close_s / 2, 22, hov_close ? kText : kTextSoft);
    }
}

void draw_achievements_list(Ui &ui, const SocialListView &social, int x, int y, int w, int h) {
    if (h <= 0 || w <= 0) return;
    if (social.achievements_loading && social.achievements.empty()) {
        ui.spinner(x + w / 2, y + h / 2 - scaled(20), scaled(22), 0.35, kAccent);
        fit_text(ui, T("Loading achievements\xE2\x80\xA6"), x + w / 2, y + h / 2 + scaled(18), kTypeSmall,
                 scaled(13), w - scaled(24), muted_color(ui), Weight::Regular, Align::Center);
        return;
    }
    if (social.achievements_unavailable) {
        ui.icon(Icon::Info, x + w / 2, y + h / 2 - scaled(24), scaled(34), muted_color(ui));
        draw_wrapped(ui, T("Xbox Live social info unavailable"), x + w / 2, y + h / 2 + scaled(12),
                     kTypeSmall, w - scaled(32), scaled(4), muted_color(ui), Weight::Regular, Align::Center, 2);
        return;
    }
    if (social.achievements.empty()) {
        ui.icon(Icon::Info, x + w / 2, y + h / 2 - scaled(24), scaled(34), muted_color(ui));
        draw_wrapped(ui, T("No recent achievements yet"), x + w / 2, y + h / 2 + scaled(12), kTypeSmall,
                     w - scaled(32), scaled(4), muted_color(ui), Weight::Regular, Align::Center, 2);
        return;
    }
    const int card_h = kGuideAchCardH;
    const int gap = kGuideAchGap;
    const int visible = application::social_visible_rows(h, card_h, gap);
    const int n = static_cast<int>(social.achievements.size());
    const int max_scroll = std::max(0, n - visible);
    const int start = application::clamp_social_scroll(social.scroll, n, visible);
    const int end = std::min(n, start + visible);
    const int bar_room = n > visible ? scaled(10) : 0;
    const int cw = w - bar_room;
    int cy = y;
    for (int i = start; i < end; i++) {
        const auto &a = social.achievements[static_cast<size_t>(i)];
        ui.rounded(x - 1, cy - 1, cw + 2, card_h + 2, kRadiusTile + 1, border_color(ui));
        ui.rounded(x, cy, cw, card_h, kRadiusTile, kOverlayBar);
        const int pad_x = scaled(16);
        const int pct = std::clamp(a.progress_pct, 0, 100);
        const std::string pct_str = std::to_string(pct) + "%";
        const int pct_w = ui.measure_raw(pct_str, scaled(18), Weight::Bold);
        ui.text_raw(pct_str, x + cw - pad_x, cy + scaled(14), scaled(18), kAccent, Weight::Bold, Align::Right);
        const std::string title = a.title_name.empty() ? std::string(T("Cloud game")) : a.title_name;
        fit_text_raw(ui, title, x + pad_x, cy + scaled(12), scaled(20), scaled(14),
                     std::max(scaled(60), cw - 2 * pad_x - pct_w - scaled(12)), kText, Weight::Bold);
        std::string count_text;
        if (a.total > 0) {
            char count_buf[64];
            snprintf(count_buf, sizeof count_buf, "%d / %d", a.unlocked, a.total);
            count_text = count_buf;
        } else {
            count_text =
                i18n::tr_replace(T("{n} unlocked"), "{n}", std::to_string(a.unlocked));
        }
        std::string score_text;
        if (a.max_score > 0) {
            char score_buf[64];
            snprintf(score_buf, sizeof score_buf, "%d / %d G", a.current_score, a.max_score);
            score_text = score_buf;
        } else if (a.current_score > 0) {
            char score_buf[32];
            snprintf(score_buf, sizeof score_buf, "%d G", a.current_score);
            score_text = score_buf;
        }
        ui.text_raw(count_text, x + pad_x, cy + scaled(46), scaled(16), kTextSoft, Weight::Regular);
        if (!score_text.empty()) {
            ui.text_raw(score_text, x + cw - pad_x, cy + scaled(46), scaled(16), muted_color(ui),
                        Weight::Regular, Align::Right);
        }
        const int tr_x = x + pad_x;
        const int tr_y = cy + card_h - scaled(18);
        const int tr_w = cw - 2 * pad_x;
        const int tr_h = scaled(6);
        ui.rounded(tr_x, tr_y, tr_w, tr_h, tr_h / 2, Color{255, 255, 255, 24});
        if (pct > 0)
            ui.rounded(tr_x, tr_y, std::max(tr_h, tr_w * pct / 100), tr_h, tr_h / 2, kAccent);
        cy += card_h + gap;
    }
    if (n > visible) {
        const int sw = scaled(4);
        const int sx = x + w - sw;
        const int track_h = std::max(scaled(40), end > start ? (end - start) * (card_h + gap) - gap : h);
        const int thumb_h = std::max(scaled(28), track_h * visible / n);
        const int thumb_y = y + (track_h - thumb_h) * start / std::max(1, max_scroll);
        ui.rounded(sx, y, sw, track_h, sw / 2, alpha(kSurfaceHigh, 180));
        ui.rounded(sx, thumb_y, sw, thumb_h, sw / 2, muted_color(ui));
    }
}

void draw_friends_list(Ui &ui, const SocialListView &social, int x, int y, int w, int h) {
    if (h <= 0 || w <= 0) return;
    if (social.friends_loading && social.friends.empty()) {
        ui.spinner(x + w / 2, y + h / 2 - scaled(20), scaled(22), 0.35, kAccent);
        fit_text(ui, T("Loading friends\xE2\x80\xA6"), x + w / 2, y + h / 2 + scaled(18), kTypeSmall, scaled(13),
                 w - scaled(24), muted_color(ui), Weight::Regular, Align::Center);
        return;
    }
    if (social.friends_unavailable) {
        ui.icon(Icon::Info, x + w / 2, y + h / 2 - scaled(24), scaled(34), muted_color(ui));
        draw_wrapped(ui, T("Xbox Live social info unavailable"), x + w / 2, y + h / 2 + scaled(12),
                     kTypeSmall, w - scaled(32), scaled(4), muted_color(ui), Weight::Regular, Align::Center, 2);
        return;
    }
    if (social.friends.empty()) {
        ui.icon(Icon::User, x + w / 2, y + h / 2 - scaled(24), scaled(34), muted_color(ui));
        draw_wrapped(ui, T("No friends online right now"), x + w / 2, y + h / 2 + scaled(12), kTypeSmall,
                     w - scaled(32), scaled(4), muted_color(ui), Weight::Regular, Align::Center, 2);
        return;
    }
    const int row_h = kGuideFriendRowH;
    const int gap = kGuideFriendGap;
    const int visible = application::social_visible_rows(h, row_h, gap);
    const int n = static_cast<int>(social.friends.size());
    const int max_scroll = std::max(0, n - visible);
    const int start = application::clamp_social_scroll(social.scroll, n, visible);
    const int end = std::min(n, start + visible);
    const int bar_room = n > visible ? scaled(10) : 0;
    const int cw = w - bar_room;
    int ry = y;
    for (int i = start; i < end; i++) {
        const auto &fr = social.friends[static_cast<size_t>(i)];
        ui.rounded(x - 1, ry - 1, cw + 2, row_h + 2, kRadiusMd + 1, border_color(ui));
        ui.rounded(x, ry, cw, row_h, kRadiusMd, kOverlayBar);
        const int av = scaled(42);
        const int ax = x + scaled(14);
        const int ay = ry + (row_h - av) / 2;
        ui.rounded(ax, ay, av, av, av / 2, kSurfaceHigh);
        const std::string &name = !fr.gamertag.empty() ? fr.gamertag : fr.display_name;
        char ch = name.empty() ? 'P' : name[0];
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        ui.text_raw(std::string(1, ch), ax + av / 2, vcenter(ui, ay, av, scaled(18), Weight::Bold), scaled(18),
                    fr.online ? kText : muted_color(ui), Weight::Bold, Align::Center);
        ui.rounded(ax + av - scaled(13), ay + av - scaled(13), scaled(13), scaled(13), scaled(7), kOverlayBar);
        ui.rounded(ax + av - scaled(10), ay + av - scaled(10), scaled(8), scaled(8), scaled(4),
                   fr.online ? kOnline : kTextDim);
        const int tx = ax + av + scaled(12);
        const int tw = std::max(scaled(60), cw - (tx - x) - scaled(14));
        fit_text_raw(ui, name.empty() ? std::string(T("Player")) : name, tx, ry + scaled(13), scaled(19),
                     scaled(14), tw, fr.online ? kText : kTextSoft, Weight::Bold);
        std::string sub;
        Color sub_c = muted_color(ui);
        if (fr.in_game && !fr.current_title.empty()) {
            sub = fr.current_title;
            sub_c = kAccent;
        } else if (!fr.presence_text.empty()) {
            sub = fr.presence_text;
            sub_c = fr.online ? kTextSoft : muted_color(ui);
        } else {
            sub = T(fr.online ? "Online" : "Offline");
            sub_c = fr.online ? kOnline : muted_color(ui);
        }
        fit_text_raw(ui, sub, tx, ry + scaled(42), scaled(15), scaled(12), tw, sub_c, Weight::Regular);
        ry += row_h + gap;
    }
    if (n > visible) {
        const int sw = scaled(4);
        const int sx = x + w - sw;
        const int track_h = std::max(scaled(40), end > start ? (end - start) * (row_h + gap) - gap : h);
        const int thumb_h = std::max(scaled(28), track_h * visible / n);
        const int thumb_y = y + (track_h - thumb_h) * start / std::max(1, max_scroll);
        ui.rounded(sx, y, sw, track_h, sw / 2, alpha(kSurfaceHigh, 180));
        ui.rounded(sx, thumb_y, sw, thumb_h, sw / 2, muted_color(ui));
    }
}

void draw_guide_overlay(Ui &ui, const Shell &sh, float progress = 1.0f) {
    const float p = motion::clamp01(progress);
    ds::sheet_scrim(ui, p, 178);
    const int slide_x = -static_cast<int>(std::lround((1.0f - p) * static_cast<float>(kGuideW)));
    const int px = kGuideX + slide_x, py = kGuideY, pw = kGuideW, ph = ui.height();
    const int pad = kGuidePad;
    const int inner_w = pw - 2 * pad;  // 447px
    ui.fill(px, py, pw, ph, kOverlay);
    ui.fill(px + pw - 1, py, 1, ph, border_color(ui));

    // Top icon-rail tab bar (y=16, 4x 65x65 radius=12 + Close 63x63).
    draw_guide_tabs(ui, px + pad, py + kGuideRailY, inner_w, sh.guide_tab, sh.social.tab_bar_focused,
                    "Home", hit::kGuideTabBase, false, hit::kGuideClose, hit::kGuideTabProfile);

    // Top gamercard (447x132, radius=12, rgba(255,255,255,0.03)).
    const int rx = px + pad;
    const int card_y = py + kGuideCardY;
    const int card_h = kGuideCardH;
    const bool f_profile = sh.guide_tab == guide_tab::kPrimary && !sh.social.tab_bar_focused &&
                           sh.overlay_focus == guide_focus::kProfile;
    const bool hov_profile = sh.guide_tab == guide_tab::kPrimary && ui.hover(hit::kGuideProfile, rx, card_y, inner_w, card_h);
    ui.rounded(rx, card_y, inner_w, card_h, kRadiusWide,
               f_profile ? kGlassButtonFocus : (hov_profile ? kGlassButtonHover : Color{255, 255, 255, 8}));
    ui.rounded_outline(rx, card_y, inner_w, card_h, kRadiusWide, 1, kOverlayBorder);
    if (f_profile) ds::focus_ring(ui, rx, card_y, inner_w, card_h, kRadiusWide, 1.0f, kFocusRing);

    const int av = 72, ax = rx + 20, ay = card_y + (card_h - av) / 2;
    if (sh.avatar) {
        ui.image_cover(sh.avatar, ax, ay, av, av);
    } else {
        ui.rounded(ax, ay, av, av, av / 2, kSurfaceHigh);
        char ch = sh.gamertag.empty() ? 'P' : sh.gamertag[0];
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        ui.text(std::string(1, ch), ax + av / 2, vcenter(ui, ay, av, 28, Weight::Bold), 28, kText,
                Weight::Bold, Align::Center);
    }
    ui.rounded(ax + av - 18, ay + av - 18, 18, 18, 9, kOverlay);
    ui.rounded(ax + av - 14, ay + av - 14, 10, 10, 5, kOnline);
    const int ptx = ax + av + 18;
    const int name_max = std::max(80, inner_w - (ptx - rx) - 20);
    fit_optional(ui, sh.gamertag, "Player", ptx, card_y + 30, kTypeTitle, 18, name_max, kText, Weight::Bold);
    ui.text(T("Online"), ptx, card_y + 68, kTypeMeta, kOnline, Weight::Regular);

    const int content_y = kGuideContentY;
    if (sh.guide_tab == guide_tab::kAchievements) {
        draw_achievements_list(ui, sh.social, rx, content_y, inner_w, (py + ph - pad) - content_y);
        return;
    }
    if (sh.guide_tab == guide_tab::kFriends) {
        draw_friends_list(ui, sh.social, rx, content_y, inner_w, (py + ph - pad) - content_y);
        return;
    }

    // Last played quick-launch card (Guide focus 1).
    int list_y = content_y;
    if (sh.has_last_played) {
        const int lh = 132;
        const bool f_last = !sh.social.tab_bar_focused && sh.overlay_focus == guide_focus::kLastPlayed;
        const bool hov_last = ui.hover(hit::kGuidePlay, rx, list_y, inner_w, lh);
        const Color lcard = f_last ? kGlassButtonFocus : (hov_last ? kGlassButtonHover : kCard);
        ui.rounded(rx, list_y, inner_w, lh, kRadiusCard, lcard);
        if (f_last) ds::focus_ring(ui, rx, list_y, inner_w, lh, kRadiusCard, 1.0f, kFocusRing);
        const int aw = 100, ah = 100, ax2 = rx + 16, ay2 = list_y + 16;
        art_rounded(ui, sh.last_played.art, ax2, ay2, aw, ah, kRadiusWide, lcard, Icon::Cloud);
        const int tx = ax2 + aw + 16;
        const int tw = inner_w - (tx - rx) - 16;
        ui.text(T("Last played"), tx, list_y + 18, kTypeCaption, muted_color(ui), Weight::Regular);
        fit_optional(ui, sh.last_played.name, "Cloud game", tx, list_y + 46, kTypeTitle, 18, tw, kText,
                     Weight::Bold);
        const int play_h = 34;
        const int play_w = ui.measure(T("Play"), kTypeMeta, Weight::Bold) + 46;
        ui.rounded(tx, list_y + lh - 16 - play_h, play_w, play_h, kRadiusPill, kAccentCta);
        ui.icon(Icon::Play, tx + 18, list_y + lh - 16 - play_h / 2, 14, kAccentCtaInk);
        ui.text(T("Play"), tx + 32, vcenter(ui, list_y + lh - 16 - play_h, play_h, kTypeMeta, Weight::Bold),
                kTypeMeta, kAccentCtaInk, Weight::Bold);
        list_y += lh + 24;
    }

    // Action list rows: 447 x 64, radius = 16, gap = 16, 26px text, pad = 16.
    struct NavRow {
        Icon icon;
        const char *label;
        int focus;
        int hit_id;
    };
    const NavRow navs[5] = {
        {Icon::Home, "Home", guide_focus::kHome, hit::kGuideRowBase + 0},
        {Icon::Library, "Library", guide_focus::kLibrary, hit::kGuideRowBase + 1},
        {Icon::Console, "My consoles", guide_focus::kConsoles, hit::kGuideRowBase + 2},
        {Icon::Clock, "Recently played", guide_focus::kRecent, hit::kGuideRowBase + 3},
        {Icon::Search, "Search", guide_focus::kSearch, hit::kGuideRowBase + 4},
    };
    int ry = list_y;
    for (const auto &row : navs) {
        const bool f = !sh.social.tab_bar_focused && sh.overlay_focus == row.focus;
        const bool hov = ui.hover(row.hit_id, rx, ry, inner_w, kGuideRowH);
        ds::action_row(ui, rx, ry, inner_w, kGuideRowH, kRadiusCard, f, hov);
        ui.icon(row.icon, rx + 16 + 14, ry + kGuideRowH / 2, 26, f || hov ? kText : kTextSoft);
        fit_text(ui, T(row.label), rx + 16 + 44, vcenter(ui, ry, kGuideRowH, kTypeTitle, f ? Weight::Bold : Weight::Regular),
                 kTypeTitle, 18, inner_w - 76, f || hov ? kText : kTextSoft,
                 f ? Weight::Bold : Weight::Regular);
        ry += kGuideRowH + kGuideRowGap;
    }

    // Bottom utility icon bar (y=968): 4x 63x63 radius=12 icon buttons.
    struct BarItem {
        Icon icon;
        int focus;
        int hit_id;
    };
    const BarItem bars[4] = {
        {Icon::Controller, guide_focus::kControllers, hit::kGuideControllers},
        {Icon::Settings, guide_focus::kSettings, hit::kGuideSettings},
        {Icon::SignOut, guide_focus::kSignOut, hit::kGuideSignOut},
        {Icon::Exit, guide_focus::kQuit, hit::kGuideQuit},
    };
    const int by = std::min(kGuideBottomBarY, ph - pad - kGuideUtilBtn);
    const int ubtn = kGuideUtilBtn;
    const int ugap = (inner_w - 4 * ubtn) / 3;
    ui.fill(rx, by - 18, inner_w, 1, kOverlayBorder);
    for (int i = 0; i < 4; i++) {
        const int bx = rx + i * (ubtn + ugap);
        const bool f = !sh.social.tab_bar_focused && sh.overlay_focus == bars[i].focus;
        const bool hov = ui.hover(bars[i].hit_id, bx, by, ubtn, ubtn);
        const bool danger = bars[i].focus == guide_focus::kSignOut || bars[i].focus == guide_focus::kQuit;
        if (f) {
            ui.rounded(bx, by, ubtn, ubtn, kRadiusIcon, kGlassButtonFocus);
            ds::focus_ring(ui, bx, by, ubtn, ubtn, kRadiusIcon, 1.0f, kFocusRing);
        } else {
            ui.rounded(bx, by, ubtn, ubtn, kRadiusIcon, hov ? kGlassButtonHover : Color{255, 255, 255, 10});
        }
        const Color ic = danger && (f || hov) ? kDangerText : (f || hov ? kText : kTextSoft);
        ui.icon(bars[i].icon, bx + ubtn / 2, by + ubtn / 2, 26, ic);
    }
}

void draw_profile_overlay(Ui &ui, const Shell &sh, bool interactive, float progress = 1.0f) {
    const int W = ui.width(), H = ui.height();
    const float p = motion::clamp01(progress);
    const int pad = kProfilePad;
    if (interactive) ds::sheet_scrim(ui, p, kScrimLight.a);
    const int pw = std::min(kProfileW, std::max(scaled(240), W - scaled(32)));
    const int slide_x = static_cast<int>(std::lround((1.0f - p) * static_cast<float>(pw + kProfileRight)));
    const int slide_y = -static_cast<int>(std::lround((1.0f - p) * static_cast<float>(scaled(14))));
    const int px = std::max(scaled(16), W - kProfileRight - pw) + slide_x;
    const int py = std::min(kProfileTop, std::max(scaled(16), H - scaled(180))) + slide_y;
    const int rows_y = py + kProfileHeaderH, row_h = kProfileRowH, row_gap = kProfileRowGap;
    const int visible_cap = std::max(1, (H - rows_y - pad + row_gap) / (row_h + row_gap));
    const int visible = std::min(profile_focus::kCount, visible_cap);
    const int focus = std::clamp(sh.overlay_focus, 0, profile_focus::kCount - 1);
    const int start = std::clamp(focus - visible + 1, 0, profile_focus::kCount - visible);
    const int ph = std::min(H - py - pad,
                            kProfileHeaderH + visible * row_h + (visible - 1) * row_gap + pad);
    if (interactive) ui.hover(hit::kProfileDismiss, 0, 0, W, H);
    ds::sheet_panel(ui, px, py, pw, ph, scaled(18), kOverlay, 150);
    if (interactive) ui.hover(hit::kProfilePanel, px, py, pw, ph);

    // Account header. Reserve space for the online chip and close pill before fitting names.
    const int av = scaled(48), ax = px + pad, ay = py + pad;
    const int cs = scaled(32), close_x = px + pw - pad - cs, close_y = ay + (av - cs) / 2;
    const int tx = ax + av + scaled(14);
    const int chip_h = scaled(28), chip_pad = scaled(10), chip_dot = scaled(8), chip_gap = scaled(6);
    const std::string online = T("Online");
    const int ow = 2 * chip_pad + chip_dot + chip_gap + ui.measure(online, scaled(14), Weight::Bold);
    const int ox = close_x - scaled(10) - ow, oy = ay + (av - chip_h) / 2;
    const int text_w = std::max(scaled(72), ox - scaled(14) - tx);
    if (sh.avatar) {
        ui.image_cover(sh.avatar, ax, ay, av, av);
    } else {
        ui.rounded(ax, ay, av, av, av / 2, kSurfaceHigh);
        char ch = sh.gamertag.empty() ? 'P' : sh.gamertag[0];
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        ui.text(std::string(1, ch), ax + av / 2, vcenter(ui, ay, av, scaled(20), Weight::Bold), scaled(20), kText,
                Weight::Bold, Align::Center);
    }
    ui.rounded(ax + av - scaled(16), ay + av - scaled(16), scaled(16), scaled(16), scaled(8), kOverlay);
    ui.rounded(ax + av - scaled(12), ay + av - scaled(12), scaled(8), scaled(8), scaled(4), kOnline);
    fit_optional(ui, sh.gamertag, "Player", tx, ay, scaled(23), scaled(17), text_w, kText, Weight::Bold);
    const std::string sub = sh.display_name.empty() ? online : sh.display_name;
    fit_text(ui, sub, tx, ay + scaled(32), scaled(17), scaled(13), text_w, muted_color(ui), Weight::Regular);
    ui.rounded(ox, oy, ow, chip_h, chip_h / 2, kSurfaceRaised);
    ui.rounded(ox + chip_pad, oy + (chip_h - chip_dot) / 2, chip_dot, chip_dot, chip_dot / 2, kOnline);
    ui.text(online, ox + chip_pad + chip_dot + chip_gap, vcenter(ui, oy, chip_h, scaled(14), Weight::Bold),
            scaled(14), kTextSoft, Weight::Bold);
    const bool hov_close = interactive && ui.hover(hit::kProfileClose, close_x, close_y, cs, cs);
    ui.rounded(close_x, close_y, cs, cs, kRadiusSm, hov_close ? kButtonHover : kSurfaceRaised);
    ui.icon(Icon::Close, close_x + cs / 2, close_y + cs / 2, scaled(15), hov_close ? kText : kTextSoft);

    struct Row {
        Icon icon;
        const char *label;
    };
    const Row rows[profile_focus::kCount] = {
        {Icon::Console, "My consoles"},
        {Icon::Controller, "Controllers"},
        {Icon::Settings, "Settings"},
        {Icon::Search, "Search"},
        {Icon::SignOut, "Sign out"},
    };
    const int rx = px + kProfileRowInset, rw = pw - 2 * kProfileRowInset;
    for (int slot = 0; slot < visible; slot++) {
        const int i = start + slot;
        const int y = rows_y + slot * (row_h + row_gap);
        const bool f = focus == i;
        const bool hov = interactive && ui.hover(hit::kProfileRowBase + i, rx, y, rw, row_h);
        if (interactive) ds::action_row(ui, rx, y, rw, row_h, kRadiusCard, f, hov);
        const bool danger = i == profile_focus::kSignOut;
        const Color ic = danger && (f || hov) ? kDangerText : (f || hov ? kText : kTextSoft);
        ui.icon(rows[i].icon, rx + 26, y + row_h / 2, 24, ic);
        fit_text(ui, T(rows[i].label), rx + 58, vcenter(ui, y, row_h, kTypeTitle, f ? Weight::Bold : Weight::Regular),
                 kTypeTitle, 18, rw - 76, ic, f ? Weight::Bold : Weight::Regular);
    }
    if (visible < profile_focus::kCount) {
        const int sw = scaled(4);
        const int track_x = px + pw - scaled(7);
        const int track_h = visible * row_h + (visible - 1) * row_gap;
        const int thumb_h = std::max(scaled(24), track_h * visible / profile_focus::kCount);
        const int max_start = profile_focus::kCount - visible;
        const int thumb_y = rows_y + (track_h - thumb_h) * start / std::max(1, max_start);
        ui.rounded(track_x, rows_y, sw, track_h, sw / 2, alpha(kSurfaceHigh, 200));
        ui.rounded(track_x, thumb_y, sw, thumb_h, sw / 2, muted_color(ui));
    }
}

void draw_shell_overlay(Ui &ui, const Shell &sh, double t, float overlay_progress) {
    (void)t;
    if (sh.confirm != kConfirmNone) {
        if (sh.overlay == Overlay::Profile) {
            ui.set_hover_enabled(false);
            draw_profile_overlay(ui, sh, false, 1.0f);
            ui.set_hover_enabled(true);
        } else if (sh.overlay == Overlay::Guide) {
            ui.set_hover_enabled(false);
            draw_guide_overlay(ui, sh, 1.0f);
            ui.set_hover_enabled(true);
        }
        if (sh.confirm == kConfirmQuit) {
            const char *body = sh.confirm_session ? "This ends your stream and closes the app."
                                                  : "Close OpenXCloud and return to your TV.";
            draw_confirm_modal(ui, "Quit app?", body, "Quit", sh.dialog_focus, Icon::Exit, true);
        } else {
            draw_confirm_modal(ui, "Sign out?", "This TV will forget your account.", "Sign out", sh.dialog_focus,
                               Icon::SignOut, true);
        }
        const char *ok = sh.hint_pad ? "A" : "OK";
        const char *back = sh.hint_pad ? "B" : "BACK";
        const Hint hints[] = {{"LEFT / RIGHT", "Choose"}, {ok, "Confirm"}, {back, "Cancel"}};
        footer_hints(ui, hints, 3, false);
        return;
    }
    const char *ok = sh.hint_pad ? "A" : "OK";
    const char *back = sh.hint_pad ? "B" : "BACK";
    if (sh.overlay == Overlay::Guide) {
        draw_guide_overlay(ui, sh, overlay_progress);
        const char *tab_key = sh.hint_pad ? "LB / RB" : "CH+ / CH-";
        const Hint hints[] = {{tab_key, "Tabs"}, {ok, "Select"}, {back, "Close"}};
        footer_hints(ui, hints, 3, false);
    } else if (sh.overlay == Overlay::Profile) {
        draw_profile_overlay(ui, sh, true, overlay_progress);
        const Hint hints[] = {{ok, "Select"}, {back, "Close"}};
        footer_hints(ui, hints, 2, false);
    }
}

void draw_header(Ui &ui, const Shell &sh, int active_nav) {
    const int W = ui.width();
    ui.gradient(0, 0, W, kHeaderGradientH, alpha(kStage, 185), alpha(kStage, 0), false);

    // Left (x=80, y=32, h=64, radius=pill): Guide pill sized to the translated label (123px in English,
    // capped at 240px so long locales and Large text never collide with the centered Home button).
    const int hy = kHeaderY;
    const int hbtn = kHeaderBtnSize;
    const int gx = kHeaderGuideX;
    const int mark = 26;
    const int left_pad = 14;
    const int icon_gap = 8;
    const int right_pad = 16;
    const std::string guide_label = T("Guide");
    const int guide_label_w = ui.measure_raw(guide_label, kTypeMeta, Weight::Bold);
    const int gw = std::clamp(left_pad + mark + icon_gap + guide_label_w + right_pad, kHeaderGuideW, 240);
    const bool f_guide = sh.header_focused && sh.header_cursor == shell_focus::kGuide;
    const bool hov_guide = ui.hover(hit::kHeaderGuide, gx, hy, gw, hbtn);
    if (f_guide) {
        ui.rounded(gx, hy, gw, hbtn, kRadiusPill, kGlassButtonFocus);
        ds::focus_ring(ui, gx, hy, gw, hbtn, kRadiusPill, 1.0f, kFocusRing);
    } else if (hov_guide) {
        ui.rounded(gx, hy, gw, hbtn, kRadiusPill, kGlassButtonHover);
    } else if (sh.overlay == Overlay::Guide) {
        ui.rounded(gx, hy, gw, hbtn, kRadiusPill, Color{255, 255, 255, 26});
    }
    brand_mark(ui, gx + left_pad, hy + (hbtn - mark) / 2, mark);
    const int guide_text_max = std::max(40, gw - left_pad - mark - icon_gap - right_pad);
    fit_text_raw(ui, guide_label, gx + left_pad + mark + icon_gap,
                 vcenter(ui, hy, hbtn, kTypeMeta, Weight::Bold), kTypeMeta, 14, guide_text_max,
                 kText, Weight::Bold);

    // Center: 3 circular 64x64 icon buttons (Home x=830, Library x=927, Search x=1025).
    struct NavItem {
        Icon icon;
        int x;
        int id;
        int cursor;
        bool active;
    };
    const NavItem nav[3] = {
        {Icon::Home, kHeaderHomeX, hit::kHeaderHome, shell_focus::kHome, active_nav == 1},
        {Icon::Library, kHeaderLibraryX, hit::kHeaderLibrary, shell_focus::kLibrary, active_nav == 3},
        {Icon::Search, kHeaderSearchX, hit::kHeaderSearch, shell_focus::kSearch, false},
    };
    for (int i = 0; i < 3; i++) {
        const int x = nav[i].x;
        const bool f = sh.header_focused && sh.header_cursor == nav[i].cursor;
        const bool hov = ui.hover(nav[i].id, x, hy, hbtn, hbtn);
        if (f) {
            ui.rounded(x, hy, hbtn, hbtn, kRadiusPill, kGlassButtonFocus);
            ds::focus_ring(ui, x, hy, hbtn, hbtn, kRadiusPill, 1.0f, kFocusRing);
        } else if (hov) {
            ui.rounded(x, hy, hbtn, hbtn, kRadiusPill, kGlassButtonHover);
        } else if (nav[i].active) {
            ui.rounded(x, hy, hbtn, hbtn, kRadiusPill, Color{255, 255, 255, 26});
        }
        const Color ic = (f || hov || nav[i].active) ? kText : Color{255, 255, 255, 190};
        ui.icon(nav[i].icon, x + hbtn / 2, hy + hbtn / 2, kNavIcon, ic);
    }

    // Right: 3 circular 64x64 icon buttons (Consoles x=1620, Controllers x=1693, Profile x=1767).
    const int rx_console = kHeaderConsolesX;
    const bool f_console = sh.header_focused && sh.header_cursor == shell_focus::kConsoles;
    const bool hov_console = ui.hover(hit::kHeaderConsoles, rx_console, hy, hbtn, hbtn);
    if (f_console) {
        ui.rounded(rx_console, hy, hbtn, hbtn, kRadiusPill, kGlassButtonFocus);
        ds::focus_ring(ui, rx_console, hy, hbtn, hbtn, kRadiusPill, 1.0f, kFocusRing);
    } else if (hov_console) {
        ui.rounded(rx_console, hy, hbtn, hbtn, kRadiusPill, kGlassButtonHover);
    } else if (active_nav == 2) {
        ui.rounded(rx_console, hy, hbtn, hbtn, kRadiusPill, Color{255, 255, 255, 26});
    }
    ui.icon(Icon::Console, rx_console + hbtn / 2, hy + hbtn / 2, kNavIcon,
            (f_console || hov_console || active_nav == 2) ? kText : Color{255, 255, 255, 190});

    const int cbx = kHeaderControllersX;
    const bool f_ctrl = sh.header_focused && sh.header_cursor == shell_focus::kControllers;
    const bool hov_ctrl = ui.hover(hit::kHeaderControllers, cbx, hy, hbtn, hbtn);
    if (f_ctrl) {
        ui.rounded(cbx, hy, hbtn, hbtn, kRadiusPill, kGlassButtonFocus);
        ds::focus_ring(ui, cbx, hy, hbtn, hbtn, kRadiusPill, 1.0f, kFocusRing);
    } else if (hov_ctrl) {
        ui.rounded(cbx, hy, hbtn, hbtn, kRadiusPill, kGlassButtonHover);
    }
    ui.icon(Icon::Controller, cbx + hbtn / 2, hy + hbtn / 2, kHeaderControllerIcon,
            (f_ctrl || hov_ctrl || sh.pad_present) ? kText : Color{255, 255, 255, 190});
    status_dot(ui, kStage, cbx + hbtn - 14, hy + hbtn - 14, 7);
    status_dot(ui, sh.pad_present ? kBrandLime : kWarning, cbx + hbtn - 14, hy + hbtn - 14, 5);

    const int ax = kHeaderProfileX;
    const bool f_profile = sh.header_focused && sh.header_cursor == shell_focus::kProfile;
    const bool hov_profile = ui.hover(hit::kHeaderProfile, ax, hy, hbtn, hbtn);
    if (sh.avatar) {
        ui.image_cover(sh.avatar, ax + 4, hy + 4, hbtn - 8, hbtn - 8);
    } else {
        ui.rounded(ax + 4, hy + 4, hbtn - 8, hbtn - 8, (hbtn - 8) / 2, kSurfaceHigh);
        char ch = sh.gamertag.empty() ? 'P' : sh.gamertag[0];
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        ui.text(std::string(1, ch), ax + hbtn / 2, vcenter(ui, hy + 4, hbtn - 8, 24, Weight::Bold), 24, kText,
                Weight::Bold, Align::Center);
    }
    if (f_profile) {
        ds::focus_ring(ui, ax, hy, hbtn, hbtn, kRadiusPill, 1.0f, kFocusRing);
    } else if (hov_profile || sh.overlay == Overlay::Profile) {
        ui.rounded_outline(ax, hy, hbtn, hbtn, kRadiusPill, 2, Color{255, 255, 255, 160});
    }
}

}  // namespace xs::screens
