// 1:1 Xbox TV (XDS) OLED Game Detail Page: full-bleed hero fading to #000000, 96px Display H1,
// #008746 primary Play CTA (461x96, r=16) with 3px #FFFFFF focus ring, glass secondary button,
// right-side rating & genre block, and lower Overview / capability cards.
#include "adapters/ui/sdl/design_system.hpp"
#include "adapters/ui/sdl/i18n.hpp"
#include "adapters/ui/sdl/screens_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

namespace {

void draw_detail_button(Ui &ui, const detail_layout::Rect &r, int hit_id, const std::string &label,
                        const std::string &sublabel, Icon icon, bool has_icon, bool focused,
                        bool primary, bool disabled, bool fluid, float focus_p) {
    const bool hov = ui.hover(hit_id, r.x, r.y, r.w, r.h);
    const ds::FocusBox fb =
        ds::focus_frame(ui, r.x, r.y, r.w, r.h, kRadiusCard, focused ? focus_p : 0.0f, kFocusRing, fluid,
                        hov, kStage, false);
    if (disabled) {
        ds::glass_surface(ui, fb.x, fb.y, fb.w, fb.h, fb.radius, focused, hov,
                          focused ? kSurfaceHigh : kCard);
    } else if (primary) {
        ui.rounded(fb.x, fb.y, fb.w, fb.h, fb.radius, focused || hov ? kAccentCtaHover : kAccentCta);
    } else {
        ds::glass_surface(ui, fb.x, fb.y, fb.w, fb.h, fb.radius, false, hov);
    }
    const Color fg = disabled ? muted_color(ui) : kText;
    const int icon_sz = 24;
    const int icon_gap = has_icon ? 12 : 0;
    const int tw = ui.measure_raw(label, kTypeTitle, Weight::Bold);
    const int total = (has_icon ? icon_sz : 0) + icon_gap + tw;
    const int sx = fb.x + (fb.w - total) / 2;
    const int label_y = sublabel.empty()
                            ? vcenter(ui, fb.y, fb.h, kTypeTitle, Weight::Bold)
                            : (fb.y + (fb.h - ui.line_height(kTypeTitle, Weight::Bold) -
                                       ui.line_height(kTypeCaption, Weight::Regular) - 2) /
                                          2);
    if (has_icon) {
        ui.icon(icon, sx + icon_sz / 2, label_y + ui.line_height(kTypeTitle, Weight::Bold) / 2, icon_sz, fg);
    }
    ui.text_raw(label, sx + (has_icon ? icon_sz + icon_gap : 0), label_y, kTypeTitle, fg, Weight::Bold,
                Align::Left);
    if (!sublabel.empty()) {
        ui.text_raw(sublabel, fb.x + fb.w / 2, label_y + ui.line_height(kTypeTitle, Weight::Bold) + 2,
                    kTypeCaption, Color{255, 255, 255, 210}, Weight::Regular, Align::Center);
    }
    if (focused) ds::focus_ring(ui, fb.x, fb.y, fb.w, fb.h, fb.radius, focus_p, kFocusRing);
}

}  // namespace

void game_detail(Ui &ui, const GameDetailState &d, MotionState *motion, double t, const Shell *shell) {
    const int W = ui.width(), H = ui.height();
    const int M = kMargin;
    const TitleTile &tile = d.tile;
    const bool fluid = motion && motion->is_fluid(t);
    const float page_p = motion ? motion->detail_enter_progress(t) : 1.0f;
    const float focus_p = fluid ? motion->focus_progress(t) : 1.0f;

    stage_bg(ui);

    // Full-bleed hero artwork backdrop fading smoothly into pure #000000 OLED.
    SDL_Texture *bg = tile.hero_art ? tile.hero_art : tile.art;
    if (bg) {
        const float art_alpha =
            fluid ? motion->art_fades.sample(reinterpret_cast<uintptr_t>(bg), t, motion->tier) : 1.0f;
        ds::cover_image(ui, bg, 0, 0, W, H, 0, art_alpha, t, fluid, kStage, Icon::Cloud);
        ui.gradient(0, 0, W * 52 / 100, H, alpha(kStage, 188), alpha(kStage, 0), true);
        ui.gradient(0, 260, W, 480, alpha(kStage, 0), kStage, false);
        ui.fill(0, 740, W, H - 740, kStage);
    }

    const bool modal = shell && (shell->overlay != Overlay::None || shell->confirm != kConfirmNone);
    if (modal) ui.set_hover_enabled(false);

    // Exact play.xbox.com Game Detail top shell header (live focusable + pointer hits).
    if (shell) {
        draw_header(ui, *shell, 0);
    }

    // Hero H1 title: exact play.xbox.com [80, 241, 1248, 202] (96px Bold, up to 2 lines).
    const std::string title = tile.name.empty() ? std::string(T("Cloud game")) : tile.name;
    const int title_w = 1248;
    int title_fs = kTypeDisplay;
    auto h1_lines = wrap_lines(ui, title, title_fs, title_w, Weight::Bold);
    if (h1_lines && h1_lines->size() > 2) {
        title_fs = 76;
        h1_lines = wrap_lines(ui, title, title_fs, title_w, Weight::Bold);
    }
    if (h1_lines && h1_lines->size() > 2) {
        title_fs = 64;
        h1_lines = wrap_lines(ui, title, title_fs, title_w, Weight::Bold);
    }
    const int shown_h1 = std::min<int>(2, h1_lines ? static_cast<int>(h1_lines->size()) : 1);
    const int title_lh = ui.line_height(title_fs, Weight::Bold);
    const int title_gap = 4;
    const int title_block_h = shown_h1 * title_lh + std::max(0, shown_h1 - 1) * title_gap;
    const int title_y = std::max(176, 443 - title_block_h);
    draw_wrapped(ui, title, M, title_y, title_fs, title_w, title_gap, kText, Weight::Bold, Align::Left, 2);

    // Publisher + Subscription capsule pills: exact play.xbox.com [80, 458], 26px Regular.
    {
        int mx = M;
        const int my = 458;
        if (!tile.publisher.empty()) {
            const int mw = fit_text_raw(ui, tile.publisher, mx, my, kTypeBody, 18, 680, kText,
                                        Weight::Regular);
            mx += mw + 16;
        }
        const int bh = 26;
        const int by = my + (ui.line_height(kTypeBody, Weight::Regular) - bh) / 2;
        if (tile.badges.game_pass)
            mx += ds::pill_badge(ui, "GAME PASS", mx, by, bh, Color{255, 255, 255, 26}, kText,
                                 kTypeBadge, 11, Weight::Bold) + 10;
        if (tile.badges.ea_play)
            mx += ds::pill_badge(ui, "EA PLAY", mx, by, bh, Color{255, 255, 255, 26}, kText,
                                 kTypeBadge, 11, Weight::Bold) + 10;
        if (tile.badges.ubisoft_plus)
            mx += ds::pill_badge(ui, "UBISOFT+", mx, by, bh, Color{255, 255, 255, 26}, kText,
                                 kTypeBadge, 11, Weight::Bold) + 10;
        if (tile.badges.owned)
            mx += ds::pill_badge(ui, T("Owned"), mx, by, bh, Color{255, 255, 255, 26}, kTextSoft,
                                 kTypeBadge, 11, Weight::Bold) + 10;
        if (tile.badges.free_to_play)
            mx += ds::pill_badge(ui, T("Free to play"), mx, by, bh, Color{255, 255, 255, 26}, kTextSoft,
                                 kTypeBadge, 11, Weight::Bold) + 10;
        if (tile.badges.early_access)
            mx += ds::pill_badge(ui, T("Early access"), mx, by, bh, Color{255, 255, 255, 26}, kTextSoft,
                                 kTypeBadge, 11, Weight::Bold) + 10;
        if (!tile.badges.cloud_playable)
            ds::pill_badge(ui, T("Unavailable"), mx, by, bh, alpha(kDanger, 68), kDangerText,
                           kTypeBadge, 11, Weight::Bold);
    }

    // Capabilities & playtime strip: x=80, y=512, 26px Bold.
    {
        std::string strip;
        auto push = [&](const std::string &part) {
            if (part.empty()) return;
            if (!strip.empty()) strip += "  \xC2\xB7  ";
            strip += part;
        };
        if (tile.supported_language_count > 0) {
            char lang_buf[64];
            snprintf(lang_buf, sizeof lang_buf, "%d %s", tile.supported_language_count,
                     T(tile.supported_language_count == 1 ? "language" : "languages"));
            push(lang_buf);
        }
        if (tile.capabilities.cloud_saves) push(T("Cloud Saves"));
        const std::string total_played = format_total_playtime_ui(d.total_playtime_minutes);
        if (!total_played.empty()) push(total_played);
        const std::string rel_played = format_relative_played_ui(tile.last_played_epoch, d.now_epoch);
        if (!rel_played.empty()) push(rel_played);
        if (!strip.empty()) {
            fit_text_raw(ui, strip, M, 512, kTypeTitle, 18, 1380, kText, Weight::Bold);
        }
    }

    // Right-side frosted rating card: exact play.xbox.com [1419, 478, 421, 191] r=32,
    // bg=rgba(19,21,22,0.7), border=1px rgba(255,255,255,0.15). Shown only when content exists.
    if (!tile.age_rating.empty() || !tile.genre.empty() || !tile.badges.cloud_playable) {
        const int card_x = 1419, card_y_r = 478, card_w_r = 421, card_h_r = 191;
        ui.rounded(card_x, card_y_r, card_w_r, card_h_r, kRadiusDialog, Color{19, 21, 22, 179});
        ui.rounded_outline(card_x, card_y_r, card_w_r, card_h_r, kRadiusDialog, 1,
                           Color{255, 255, 255, 38});
        const bool has_badge = !tile.age_rating.empty();
        if (has_badge) {
            const int bsz = 72;
            const int bx = card_x + 31;
            const int by = card_y_r + 31;
            ui.rounded(bx, by, bsz, bsz, kRadiusIcon, kCard);
            ui.rounded_outline(bx, by, bsz, bsz, kRadiusIcon, 1, Color{255, 255, 255, 48});
            fit_text_raw(ui, tile.age_rating, bx + bsz / 2, vcenter(ui, by, bsz, kTypeMeta, Weight::Bold),
                         kTypeMeta, 13, bsz - 12, kText, Weight::Bold, Align::Center);
        }
        const int rx = has_badge ? (card_x + 119) : (card_x + 31);
        const int rw = (card_x + card_w_r - 31) - rx;
        int ry = card_y_r + 32;
        if (has_badge) {
            fit_text_raw(ui, tile.age_rating, rx, ry, kTypeMeta, 16, rw, kText, Weight::Bold);
            ry += 40;
        }
        if (!tile.genre.empty()) {
            fit_text_raw(ui, tile.genre, rx, ry, kTypeMeta, 16, rw, kText, Weight::Regular);
            ry += 40;
        }
        if (!tile.badges.cloud_playable) {
            draw_wrapped(ui, T("Not on Cloud Gaming"), rx, ry, kTypeCaption, rw, 2, kWarning,
                         Weight::Regular, Align::Left, 2);
        } else if (has_badge) {
            draw_wrapped(ui, T("Parental control information below."), rx, ry, kTypeCaption, rw, 2,
                         muted_color(ui), Weight::Regular, Align::Left, 2);
        }
    }

    // Action Buttons: exact play.xbox.com [80, 574, 458, 95], r=16, #008746. Show Back only if unplayable.
    const bool header_owns_focus = shell && shell->header_focused;
    const bool playable = tile.badges.cloud_playable;
    const std::string play_label = playable ? std::string(T("Play with cloud")) : std::string(T("Unavailable"));
    const std::string back_label = T("Back");
    const detail_layout::ActionButtons btns =
        detail_layout::compute_buttons(M, 574, 458, 200, 95, 8);
    const bool play_focused = !header_owns_focus && !modal &&
                              (playable ? true : (d.focus == detail_focus::kPlay));
    draw_detail_button(ui, btns.play, hit::kDetailPlay, play_label, std::string(),
                       playable ? Icon::Play : Icon::Warning, true,
                       play_focused, playable, !playable, fluid, focus_p);
    if (!playable) {
        draw_detail_button(ui, btns.back, hit::kDetailBack, back_label, std::string(), Icon::ChevronLeft,
                           false, !header_owns_focus && !modal && d.focus == detail_focus::kBack, false,
                           false, fluid, focus_p);
    }

    // Lower section ("Overview"): heading x=80, y=734 (32px Bold), cards at y=798 (r=16, #1E2023).
    ui.text(T("Overview"), M, 734, kTypeSection, kText, Weight::Bold);
    const int card_y = 798;
    const int card_h = 204;
    const int desc_w = tile.description.empty() ? 0 : 864;
    if (!tile.description.empty()) {
        ds::sheet_panel(ui, M, card_y, desc_w, card_h, kRadiusCard, kCard, 0, kOverlayBorder);
        draw_wrapped(ui, tile.description, M + 28, card_y + 24, kTypeMeta, desc_w - 56, 6, kTextSoft,
                     Weight::Regular, Align::Left, 5);
    }

    // Capability cards (428 wide, #1E2023, r=16).
    std::vector<std::string> caps;
    if (tile.badges.cloud_playable) caps.emplace_back(T("Cloud Gaming"));
    if (tile.capabilities.optimized_nextgen) caps.emplace_back(T("Optimized"));
    if (tile.capabilities.smart_delivery) caps.emplace_back(T("Smart Delivery"));
    if (tile.capabilities.achievements) caps.emplace_back(T("Achievements"));
    if (tile.capabilities.cloud_saves) caps.emplace_back(T("Cloud Saves"));
    if (tile.capabilities.mouse_keyboard) caps.emplace_back(T("Mouse & Keyboard"));
    if (tile.capabilities.touch_controls) caps.emplace_back(T("Touch"));
    if (!caps.empty()) {
        const int cap_x = desc_w > 0 ? (M + desc_w + 16) : M;
        const int cap_w = desc_w > 0 ? std::min(428, W - M - cap_x) : 428;
        ds::sheet_panel(ui, cap_x, card_y, cap_w, card_h, kRadiusCard, kCard, 0, kOverlayBorder);
        ui.text(T("Capabilities"), cap_x + 24, card_y + 20, kTypeMeta, muted_color(ui), Weight::Bold);
        int py = card_y + 62;
        for (size_t i = 0; i < caps.size() && i < 4; i++) {
            ui.icon(Icon::Check, cap_x + 34, py + 14, 18, kAccentCta);
            fit_text_raw(ui, caps[i], cap_x + 54, py, kTypeMeta, 15, cap_w - 74, kText, Weight::Regular);
            py += 32;
        }
    }

    if (page_p < 0.999f) {
        const int veil_a = std::clamp(static_cast<int>(std::lround((1.0f - page_p) * 190.0f)), 0, 255);
        if (veil_a > 0) ui.fill(0, 0, W, H, alpha(kStage, veil_a));
    }

    if (modal) {
        ui.set_hover_enabled(true);
        const float op = (motion && shell->confirm == kConfirmNone) ? motion->overlay_progress(t) : 1.0f;
        draw_shell_overlay(ui, *shell, t, op);
    }
}

}  // namespace xs::screens