// OLED Game Detail Page: full-bleed hero backdrop fading to #000000, editorial metadata
// hierarchy, capability chips and primary Signal Lime Play action.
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

int draw_pill_flow(Ui &ui, const std::vector<std::string> &labels, int x, int y, int max_w, int h,
                   int gap_x, int gap_y, Color bg, Color fg, int font_size, Weight weight) {
    int cx = x;
    int cy = y;
    for (const auto &label : labels) {
        if (label.empty()) continue;
        const int pad_x = scaled(13);
        const int pw = std::max(h, ui.measure_raw(label, font_size, weight) + 2 * pad_x);
        if (cx > x && cx + pw > x + max_w) {
            cx = x;
            cy += h + gap_y;
        }
        ui.rounded(cx, cy, pw, h, h / 2, bg);
        ui.text_raw(label, cx + pw / 2, vcenter(ui, cy, h, font_size, weight), font_size, fg, weight,
                    Align::Center);
        cx += pw + gap_x;
    }
    return labels.empty() ? y : (cy + h);
}

void draw_detail_button(Ui &ui, const detail_layout::Rect &r, int hit_id, const std::string &label,
                        Icon icon, bool has_icon, bool focused, bool primary, bool disabled,
                        bool fluid, float focus_p, double time_s) {
    (void)time_s;
    const bool hov = ui.hover(hit_id, r.x, r.y, r.w, r.h);
    const int rad = kRadiusPill;
    const Color ring = disabled ? muted_color(ui) : (primary ? kAccent : kText);
    const ds::FocusBox fb =
        ds::focus_frame(ui, r.x, r.y, r.w, r.h, rad, focused ? focus_p : 0.0f, ring, fluid, hov,
                        kStage, false);
    Color bg = kButton;
    Color fg = kText;
    if (disabled) {
        bg = focused ? kSurfaceHigh : kSurfaceRaised;
        fg = muted_color(ui);
    } else if (primary) {
        bg = kAccent;
        fg = kAccentInk;
    } else if (focused) {
        bg = kText;
        fg = Color{17, 18, 19};
    } else if (hov) {
        bg = kButtonHover;
        fg = kText;
    }
    ui.rounded(fb.x, fb.y, fb.w, fb.h, fb.radius, bg);
    const int fs = kTypeCard;
    const int icon_sz = scaled(20);
    const int icon_gap = has_icon ? scaled(10) : 0;
    const int tw = ui.measure_raw(label, fs, Weight::Bold);
    const int total = (has_icon ? icon_sz : 0) + icon_gap + tw;
    const int sx = fb.x + (fb.w - total) / 2;
    if (has_icon) {
        ui.icon(icon, sx + icon_sz / 2, fb.y + fb.h / 2, icon_sz, fg);
    }
    ui.text_raw(label, sx + (has_icon ? icon_sz + icon_gap : 0),
                vcenter(ui, fb.y, fb.h, fs, Weight::Bold), fs, fg, Weight::Bold, Align::Left);
}

}  // namespace

void game_detail(Ui &ui, const GameDetailState &d, MotionState *motion, double t) {
    const int W = ui.width(), H = ui.height();
    const int M = kMargin;
    const TitleTile &tile = d.tile;
    const bool fluid = motion && motion->is_fluid(t);
    const float page_p = motion ? motion->detail_enter_progress(t) : 1.0f;
    const float focus_p = fluid ? motion->focus_progress(t) : 1.0f;

    stage_bg(ui);

    // Full-bleed hero artwork backdrop (cover art fallback if hero art has not arrived yet).
    SDL_Texture *bg = tile.hero_art ? tile.hero_art : tile.art;
    if (bg) {
        const float art_alpha =
            fluid ? motion->art_fades.sample(reinterpret_cast<uintptr_t>(bg), t, motion->tier) : 1.0f;
        ds::cover_image(ui, bg, 0, 0, W, H, 0, art_alpha, t, fluid, kStage, Icon::Cloud);
        // Horizontal OLED scrim fading hero art cleanly into pitch-black on the left.
        ui.gradient(0, 0, W * 72 / 100, H, alpha(kStage, 248), alpha(kStage, 0), true);
        // Extra left anchor scrim behind title/description for guaranteed contrast.
        ui.gradient(0, 0, W * 46 / 100, H, alpha(kStage, 232), alpha(kStage, 0), true);
        // Bottom scrim melting into pure #000000 OLED floor.
        ui.gradient(0, H * 46 / 100, W, H - H * 46 / 100, alpha(kStage, 0), kStage, false);
        // Subtle top vignette for header readability.
        ui.gradient(0, 0, W, scaled(160), alpha(kStage, 180), alpha(kStage, 0), false);
    }

    // Minimal header chrome matching Pairing.
    const int mark_y = scaled(26), mark_sz = scaled(34);
    brand_mark(ui, M, mark_y, mark_sz);
    if (d.pad_present || !d.pad_name.empty() || d.hint_pad) {
        const std::string label =
            d.pad_present ? (d.pad_name.empty() ? std::string(T("Controller")) : d.pad_name)
                          : std::string(T("Remote"));
        const int pad = scaled(14), icon = scaled(18), gap = scaled(8), h = scaled(38);
        const int lw = std::min(ui.measure_raw(label, scaled(16), Weight::Regular), scaled(210));
        const int pw = 2 * pad + icon + gap + lw;
        const int px = W - M - pw, py = mark_y + (mark_sz - h) / 2;
        ui.rounded(px, py, pw, h, h / 2, alpha(kSurfaceRaised, 220));
        ui.icon(Icon::Controller, px + pad + icon / 2, py + h / 2, icon,
                d.pad_present ? kAccent : muted_color(ui));
        fit_text_raw(ui, label, px + pad + icon + gap, vcenter(ui, py, h, scaled(16), Weight::Regular),
                     scaled(16), scaled(13), lw, d.pad_present ? kTextSoft : muted_color(ui), Weight::Regular,
                     Align::Left);
    }

    // Left editorial column.
    const int col_x = M;
    const int col_w = std::min(scaled(900), W * 54 / 100);
    int y = scaled(210);

    // Entitlement & playability badge row (trademark-safe OLED typographic pills).
    {
        const int bh = scaled(30);
        int bx = col_x;
        const int bgap = scaled(10);
        if (tile.badges.game_pass)
            bx += draw_styled_badge(ui, BadgeStyle::GamePass, "GAME PASS", bx, y, bh) + bgap;
        if (tile.badges.ea_play)
            bx += draw_styled_badge(ui, BadgeStyle::EaPlay, "EA PLAY", bx, y, bh) + bgap;
        if (tile.badges.ubisoft_plus)
            bx += draw_styled_badge(ui, BadgeStyle::UbisoftPlus, "UBISOFT+", bx, y, bh) + bgap;
        if (tile.badges.owned)
            bx += draw_styled_badge(ui, BadgeStyle::Neutral, T("Owned"), bx, y, bh) + bgap;
        if (tile.badges.free_to_play)
            bx += draw_styled_badge(ui, BadgeStyle::Neutral, T("Free to play"), bx, y, bh) + bgap;
        if (tile.badges.early_access)
            bx += draw_styled_badge(ui, BadgeStyle::Neutral, T("Early access"), bx, y, bh) + bgap;
        if (tile.badges.cloud_playable)
            bx += draw_styled_badge(ui, BadgeStyle::Cloud, T("Cloud"), bx, y, bh) + bgap;
        else
            bx += draw_styled_badge(ui, BadgeStyle::Unavailable, T("Unavailable"), bx, y, bh) + bgap;
        y += bh + scaled(22);
    }

    // Hero title (up to 2 lines).
    const std::string title = tile.name.empty() ? std::string(T("Cloud game")) : tile.name;
    const int title_after = draw_wrapped(ui, title, col_x, y, kTypeHero, col_w, scaled(6), kText,
                                         Weight::Bold, Align::Left, 2);
    y = title_after + scaled(10);

    // Publisher · Genre + Age rating + Languages + Relative last-played + Total playtime pills.
    {
        std::string pub_genre;
        if (!tile.publisher.empty()) pub_genre = tile.publisher;
        if (!tile.genre.empty()) {
            if (!pub_genre.empty()) pub_genre += " \xC2\xB7 ";
            pub_genre += tile.genre;
        }
        const int meta_h = scaled(32);
        int mx = col_x;
        const std::string rel_played = format_relative_played_ui(tile.last_played_epoch, d.now_epoch);
        const std::string total_played = format_total_playtime_ui(d.total_playtime_minutes);
        if (!pub_genre.empty()) {
            const int max_meta_w =
                std::max(scaled(220), col_w - (tile.age_rating.empty() ? 0 : scaled(140)) -
                                          (tile.supported_language_count > 0 ? scaled(180) : 0));
            const int mw = fit_text_raw(ui, pub_genre, mx,
                                        vcenter(ui, y, meta_h, kTypeBody, Weight::Regular), kTypeBody,
                                        scaled(16), max_meta_w, kTextSoft, Weight::Regular, Align::Left);
            mx += mw + scaled(16);
        }
        if (!tile.age_rating.empty()) {
            mx += ds::pill_badge(ui, tile.age_rating, mx, y, meta_h, kSurfaceRaised, kText,
                                 kTypeBadge, scaled(12)) +
                  scaled(10);
        }
        if (tile.supported_language_count > 0) {
            char lang_buf[64];
            snprintf(lang_buf, sizeof lang_buf, "%d %s", tile.supported_language_count,
                     T(tile.supported_language_count == 1 ? "language" : "languages"));
            mx += ds::pill_badge(ui, lang_buf, mx, y, meta_h, kSurfaceRaised, kTextSoft, kTypeBadge,
                                 scaled(12), Weight::Regular) +
                  scaled(10);
        }
        if (!pub_genre.empty() || !tile.age_rating.empty() || tile.supported_language_count > 0)
            y += meta_h + scaled(12);
        if (!rel_played.empty() || !total_played.empty()) {
            int px = col_x;
            if (!rel_played.empty())
                px += ds::pill_badge(ui, rel_played, px, y, scaled(28), kOverlayBar, kTextSoft,
                                     kTypeBadge, scaled(11), Weight::Regular) +
                      scaled(10);
            if (!total_played.empty())
                ds::pill_badge(ui, total_played, px, y, scaled(28), alpha(kAccent, 28), kAccent,
                               kTypeBadge, scaled(11), Weight::Bold);
            y += scaled(28) + scaled(18);
        } else {
            y += scaled(14);
        }
    }

    // Primary action row: Signal Lime Play button + secondary Back button.
    const bool playable = tile.badges.cloud_playable;
    const std::string play_label = playable ? std::string(T("Play")) : std::string(T("Unavailable"));
    const std::string back_label = T("Back");
    const int btn_h = scaled(62);
    const int btn_gap = scaled(18);
    const int play_w = std::max(scaled(210), ui.measure_raw(play_label, kTypeCard, Weight::Bold) +
                                                 scaled(86));
    const int back_w = std::max(scaled(150), ui.measure_raw(back_label, kTypeCard, Weight::Bold) +
                                                 scaled(64));
    const detail_layout::ActionButtons btns =
        detail_layout::compute_buttons(col_x, y, play_w, back_w, btn_h, btn_gap);
    draw_detail_button(ui, btns.play, hit::kDetailPlay, play_label,
                       playable ? Icon::Play : Icon::Warning, true, d.focus == detail_focus::kPlay,
                       playable, !playable, fluid, focus_p, t);
    draw_detail_button(ui, btns.back, hit::kDetailBack, back_label, Icon::ChevronLeft, false,
                       d.focus == detail_focus::kBack, false, false, fluid, focus_p, t);
    y += btn_h + scaled(18);

    if (!playable) {
        y = draw_wrapped(ui, T("Not available on Xbox Cloud Gaming"), col_x, y, kTypeSmall, col_w,
                         scaled(4), kWarning, Weight::Regular, Align::Left, 2) +
            scaled(12);
    } else {
        y += scaled(14);
    }

    // Capability chips.
    std::vector<std::string> caps;
    if (tile.badges.cloud_playable) caps.emplace_back(T("Cloud Gaming"));
    if (tile.capabilities.optimized_nextgen) caps.emplace_back(T("Optimized"));
    if (tile.capabilities.smart_delivery) caps.emplace_back(T("Smart Delivery"));
    if (tile.capabilities.achievements) caps.emplace_back(T("Achievements"));
    if (tile.capabilities.cloud_saves) caps.emplace_back(T("Cloud Saves"));
    if (tile.capabilities.mouse_keyboard) caps.emplace_back(T("Mouse & Keyboard"));
    if (tile.capabilities.touch_controls) caps.emplace_back(T("Touch"));
    if (!caps.empty()) {
        y = draw_pill_flow(ui, caps, col_x, y, col_w, scaled(32), scaled(10), scaled(10),
                           alpha(kSurfaceRaised, 235), kTextSoft, kTypeBadge, Weight::Regular) +
            scaled(26);
    }

    // Wrapped description copy (keep clear of footer hints).
    if (!tile.description.empty()) {
        const int max_desc_y = H - kFooterScrimH - scaled(32);
        const int lh = ui.line_height(kTypeBody, Weight::Regular) + scaled(6);
        const int avail_lines = std::clamp((max_desc_y - y) / std::max(1, lh), 1, 5);
        draw_wrapped(ui, tile.description, col_x, y, kTypeBody, std::min(col_w, scaled(820)),
                     scaled(6), kTextSoft, Weight::Regular, Align::Left, avail_lines);
    }

    // Footer hints.
    if (!d.suppress_hints) {
        const char *ok = d.hint_pad ? "A" : "OK";
        const char *back = d.hint_pad ? "B" : "BACK";
        const char *ok_action =
            (d.focus == detail_focus::kPlay && playable) ? "Play" : "Select";
        const Hint hints[] = {{"LEFT / RIGHT", "Choose"}, {ok, ok_action}, {back, "Back"}};
        footer_hints(ui, hints, 3);
    }

    // Smooth OLED page-enter fade without mutating any texture alpha mod.
    if (page_p < 0.999f) {
        const int veil_a = std::clamp(static_cast<int>(std::lround((1.0f - page_p) * 190.0f)), 0, 255);
        if (veil_a > 0) ui.fill(0, 0, W, H, alpha(kStage, veil_a));
    }
}

}  // namespace xs::screens
