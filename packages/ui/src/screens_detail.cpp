// XDS Game Detail screen: full-bleed hero with dual scrims, 96px Display H1,
// #008746 primary Play CTA (458x95, r=16) with soft white XDS focus halo,
// right-hand frosted rating card, lower About & Capabilities pills, and shimmer skeleton.
#include "design_system.hpp"
#include "i18n.hpp"
#include "screens_internal.hpp"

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
                        Icon icon, bool has_icon, bool focused, bool primary, bool disabled, bool fluid,
                        float focus_p, bool accent_active = false, int clip_top = -1,
                        int clip_bottom = -1, int radius_override = -1, int font_size_override = -1) {
    const bool show_foc = ds::show_focus_ring(ui, focused);
    const bool hov = (clip_top >= 0 && clip_bottom >= 0)
                         ? hover_clipped(ui, hit_id, r.x, r.y, r.w, r.h, clip_top, clip_bottom)
                         : ui.hover(hit_id, r.x, r.y, r.w, r.h);
    const int rad = radius_override >= 0 ? radius_override : kRadiusCard;
    const int fs = font_size_override > 0 ? font_size_override : kTypeTitle;
    const ds::FocusBox fb = ds::focus_frame(ui, r.x, r.y, r.w, r.h, rad, show_foc ? focus_p : 0.0f,
                                            kFocusRing, fluid, hov, kStage, false);
    if (disabled) {
        ui.rounded(fb.x, fb.y, fb.w, fb.h, fb.radius, show_foc ? kSurfaceRaised : kCard);
        ui.rounded_outline(fb.x, fb.y, fb.w, fb.h, fb.radius, 1, kHairline);
    } else if (primary) {
        ui.rounded(fb.x, fb.y, fb.w, fb.h, fb.radius, show_foc || hov ? kAccentCtaHover : kAccentCta);
    } else if (accent_active) {
        ui.rounded(fb.x, fb.y, fb.w, fb.h, fb.radius,
                   show_foc || hov ? Color{32, 50, 34, 230} : Color{24, 36, 26, 210});
        ui.rounded_outline(fb.x, fb.y, fb.w, fb.h, fb.radius, 1, alpha(kBrandLime, 130));
    } else {
        ui.rounded(fb.x, fb.y, fb.w, fb.h, fb.radius, show_foc || hov ? kGlassButtonHover : kGlassButton);
        ui.rounded_outline(fb.x, fb.y, fb.w, fb.h, fb.radius, 1, Color{107, 117, 132, 64});
    }
    const Color fg = disabled ? muted_color(ui) : kText;
    const Color icon_col = accent_active ? kBrandLime : fg;
    const int icon_sz = font_size_override > 0 ? std::clamp(fs, 18, 22) : 24;
    const int icon_gap = has_icon ? (font_size_override > 0 ? 10 : 12) : 0;
    const int inner_pad = font_size_override > 0 ? 18 : 24;
    const int max_text_w = std::max(40, fb.w - 2 * inner_pad - (has_icon ? (icon_sz + icon_gap) : 0));
    const int natural_tw = ui.measure_raw(label, fs, Weight::Bold);
    const int shown_tw = std::min(natural_tw, max_text_w);
    const int total = (has_icon ? icon_sz : 0) + icon_gap + shown_tw;
    const int sx = fb.x + (fb.w - total) / 2;
    const int label_y = vcenter(ui, fb.y, fb.h, fs, Weight::Bold);
    if (has_icon) {
        ui.icon(icon, sx + icon_sz / 2, fb.y + fb.h / 2, icon_sz, icon_col);
    }
    fit_text_raw(ui, label, sx + (has_icon ? icon_sz + icon_gap : 0), label_y, fs,
                 font_size_override > 0 ? 14 : 18, max_text_w, fg, Weight::Bold, Align::Left);
    if (show_foc) ds::focus_ring(ui, fb.x, fb.y, fb.w, fb.h, fb.radius, focus_p, kFocusRing);
}

void draw_detail_loading(Ui &ui, const Shell *shell, double t, MotionTier tier) {
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const float shimmer = motion::shimmer_phase(t, tier);

    if (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait) {
        const ShellChromeMetrics cm = shell_chrome_metrics(ui);
        const bool phone_port = (mode == LayoutMode::PhonePortrait);
        const int m_l = cm.margin_x + safe.left;
        const int cw = std::max(300, W - m_l - cm.margin_x - safe.right);
        const int hero_h = std::min(W * 9 / 16, phone_port ? 420 : 580);
        const int bottom_lim = content_bottom_y(ui) - 16;
        ui.shimmer_rect(0, 0, W, hero_h, 0, shimmer);
        int cy = hero_h - 60;
        ui.shimmer_rect(m_l, cy, cw * 78 / 100, phone_port ? 56 : 70, 12, shimmer - 0.06f);
        cy += phone_port ? 72 : 88;
        ui.shimmer_rect(m_l, cy, cw * 55 / 100, 28, 8, shimmer - 0.10f);
        cy += 46;
        ui.shimmer_rect(m_l, cy, cw, phone_port ? 86 : 84, kRadiusCard, shimmer - 0.14f);
        cy += (phone_port ? 86 : 84) + 14;
        ui.shimmer_rect(m_l, cy, cw, phone_port ? 76 : 74, kRadiusCard, shimmer - 0.18f);
        cy += (phone_port ? 76 : 74) + 24;
        if (cy + 112 <= bottom_lim) ui.shimmer_rect(m_l, cy, cw, 112, kRadiusCard, shimmer - 0.22f);
        if (shell) draw_header(ui, *shell, 0);
        return;
    }
    if (mode == LayoutMode::PhoneLandscape) {
        const ShellChromeMetrics cm = shell_chrome_metrics(ui);
        const int m_l = cm.margin_x + safe.left;
        const int right = W - cm.margin_x - safe.right;
        const int cw = std::max(320, right - m_l);
        const int card_w_r = std::min(380, cw * 28 / 100);
        const int card_x = right - card_w_r;
        const int bottom_lim = content_bottom_y(ui) - 16;
        ui.radial_wash(0, 0, W, H, 0.65f, 0.25f, 0.50f, 0.65f, Color{72, 80, 92, 95});
        int cy = cm.header_bottom + 24;
        ui.shimmer_rect(m_l, cy, std::min(560, card_x - m_l - 32), 58, 10, shimmer);
        ui.shimmer_rect(m_l, cy + 72, std::min(380, card_x - m_l - 32), 28, 8, shimmer - 0.08f);
        ui.shimmer_rect(m_l, cy + 120, std::min(360, (card_x - m_l) / 2), 72, kRadiusCard, shimmer - 0.12f);
        ui.shimmer_rect(card_x, cm.header_bottom + 72, card_w_r, 156, kRadiusPanel, shimmer - 0.16f);
        const int lower_y = cy + 220;
        if (lower_y + 120 <= bottom_lim) {
            ui.shimmer_rect(m_l, lower_y, cw * 52 / 100, std::min(140, bottom_lim - lower_y), kRadiusCard,
                            shimmer - 0.20f);
        }
        if (shell) draw_header(ui, *shell, 0);
        return;
    }

    const int m_l = kMargin + safe.left;
    const int right = W - kMargin - safe.right;
    const int cw = std::max(320, right - m_l);
    const int card_w_r = std::min(421, cw / 3);
    const int card_x = right - card_w_r;
    ui.radial_wash(0, 0, W, 920, 0.65f, 0.25f, 0.50f, 0.65f, Color{72, 80, 92, 95});
    ui.shimmer_rect(m_l, 300, std::min(680, card_x - m_l - 40), 76, 12, shimmer);
    ui.shimmer_rect(m_l, 392, std::min(420, card_x - m_l - 40), 48, 10, shimmer - 0.06f);
    ui.shimmer_rect(m_l, 460, std::min(310, cw / 3), 28, 8, shimmer - 0.10f);
    ui.shimmer_rect(m_l, 508, std::min(460, cw / 2), 28, 8, shimmer - 0.12f);
    ui.shimmer_rect(m_l, 574, std::min(458, cw / 3), 95, kRadiusCard, shimmer - 0.15f);
    ui.shimmer_rect(card_x, 478, card_w_r, 191, kRadiusDialog, shimmer - 0.20f);
    ui.shimmer_rect(m_l, 734, 180, 30, 8, shimmer - 0.22f);
    const int sk_gap = 16;
    const int sk_w = (cw - 3 * sk_gap) / 4;
    for (int i = 0; i < 4; ++i) {
        ui.shimmer_rect(m_l + i * (sk_w + sk_gap), 792, sk_w, 220, kRadiusCard,
                        shimmer - 0.24f - static_cast<float>(i) * 0.06f);
    }
    if (shell) draw_header(ui, *shell, 0);
}

std::vector<std::string> collect_detail_capabilities(const TitleTile &tile, bool compact_landscape) {
    std::vector<std::string> caps;
    if (tile.badges.cloud_playable) caps.emplace_back(T("Cloud Gaming"));
    if (tile.capabilities.optimized_nextgen) caps.emplace_back(T("Optimized"));
    if (!compact_landscape && tile.capabilities.smart_delivery) caps.emplace_back(T("Smart Delivery"));
    if (tile.capabilities.achievements) caps.emplace_back(T("Achievements"));
    if (tile.capabilities.cloud_saves) caps.emplace_back(T("Cloud Saves"));
    if (!compact_landscape && tile.capabilities.mouse_keyboard) caps.emplace_back(T("Mouse & Keyboard"));
    if (tile.capabilities.touch_controls) caps.emplace_back(T("Touch"));
    return caps;
}

int measure_wrapped_block_h(Ui &ui, const std::string &text, int size, int max_w, int line_gap,
                            Weight w, int max_lines) {
    if (text.empty() || max_lines <= 0 || max_w <= 0) return 0;
    const WrappedLines lines = wrap_lines(ui, text, size, max_w, w);
    const int count = lines ? std::min<int>(static_cast<int>(lines->size()), max_lines) : 1;
    return wrapped_block_advance_px(count, ui.line_height(size, w), line_gap);
}

int measure_capability_pills_h(Ui &ui, const std::vector<std::string> &caps, int max_w, int font_size,
                               int pill_h, int pill_pad_x, int pill_gap) {
    if (caps.empty()) return 0;
    int px = 0;
    int py = 0;
    for (const std::string &cap : caps) {
        const int tw = ui.measure_raw(cap, font_size, Weight::Bold);
        const int pw = std::min(max_w, tw + pill_pad_x);
        if (px + pw > max_w && px > 0) {
            px = 0;
            py += pill_h + pill_gap;
        }
        px += pw + pill_gap;
    }
    return py + pill_h;
}

struct PortableDetailLayout {
    DetailScrollMetrics metrics;
    int title_fs = 56;
    int hero_h = 0;
    int start_cy = 0;
    int about_max_lines = 12;
    std::vector<std::string> caps;
};

PortableDetailLayout compute_portable_detail_layout(Ui &ui, const GameDetailState &d) {
    PortableDetailLayout out;
    const LayoutMode mode = ui.layout_mode();
    const bool is_portrait = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait);
    const bool is_phone_land = (mode == LayoutMode::PhoneLandscape);
    if (!is_portrait && !is_phone_land) return out;

    const int W = ui.width();
    const SafeInsets safe = ui.safe_insets();
    const ShellChromeMetrics cm = shell_chrome_metrics(ui);
    const int M = cm.margin_x + safe.left;
    const int right = W - cm.margin_x - safe.right;
    const int cw = std::max(320, right - M);
    const TitleTile &tile = d.tile;
    const std::string title = tile.name.empty() ? std::string(T("Cloud game")) : tile.name;

    out.metrics.scrollable = true;
    out.metrics.content_top = cm.header_bottom;
    out.metrics.view_bottom = content_bottom_y(ui) - 16;
    out.metrics.viewport_h = std::max(1, out.metrics.view_bottom - out.metrics.content_top);

    if (is_portrait) {
        const bool phone_port = (mode == LayoutMode::PhonePortrait);
        out.hero_h = std::min(W * 9 / 16, phone_port ? 380 : 540);
        out.start_cy = out.hero_h - (phone_port ? 72 : 90);
        int cy = out.start_cy;
        out.title_fs = phone_port ? 40 : 62;
        auto h1_lines = wrap_lines(ui, title, out.title_fs, cw, Weight::Bold);
        if (h1_lines && h1_lines->size() > 2) {
            out.title_fs = phone_port ? 32 : 48;
        }
        cy += measure_wrapped_block_h(ui, title, out.title_fs, cw, 4, Weight::Bold, 2) + 8;
        cy += ui.line_height(phone_port ? 19 : kTypeBody, Weight::Regular) + 8;   // publisher + badge
        cy += ui.line_height(phone_port ? 16 : kTypeMeta, Weight::Regular) + 18;  // metadata strip

        const int play_h = phone_port ? 58 : 66;
        const int sec_h = phone_port ? 50 : 56;
        out.metrics.buttons_top = cy;
        out.metrics.buttons_h = play_h + 12 + sec_h;
        cy += out.metrics.buttons_h + 20;

        if (!tile.age_rating.empty() || !tile.genre.empty() || !tile.badges.cloud_playable) {
            cy += (phone_port ? 84 : 96) + 16;
        }
        const int card_pad = phone_port ? 18 : 22;
        const int sec_fs = phone_port ? 21 : kTypeSection;
        const int body_fs = phone_port ? 18 : kTypeBody;
        if (!tile.description.empty()) {
            const int head_h = ui.line_height(sec_fs, Weight::Bold) + 8;
            const int desc_h = measure_wrapped_block_h(ui, tile.description, body_fs, cw - 2 * card_pad, 5,
                                                       Weight::Regular, out.about_max_lines);
            cy += card_pad * 2 + head_h + desc_h + 16;
        }
        out.caps = collect_detail_capabilities(tile, false);
        if (!out.caps.empty()) {
            const int head_h = ui.line_height(sec_fs, Weight::Bold) + 12;
            const int pills_h = measure_capability_pills_h(ui, out.caps, cw - 2 * card_pad,
                                                           phone_port ? 16 : kTypeMeta,
                                                           phone_port ? 36 : 44,
                                                           phone_port ? 26 : 34, 8);
            cy += card_pad * 2 + head_h + pills_h + 12;
        }
        out.metrics.content_h = std::max(0, cy - out.metrics.content_top);
        out.metrics.max_scroll_px = std::max(0, cy - out.metrics.view_bottom);
        return out;
    }

    // PhoneLandscape
    const int card_w_r = std::min(360, cw * 28 / 100);
    const int card_x = right - card_w_r;
    const int left_w = std::max(320, card_x - M - 28);
    out.start_cy = cm.header_bottom + 16;
    int cy = out.start_cy;
    out.title_fs = 44;
    cy += measure_wrapped_block_h(ui, title, out.title_fs, left_w, 4, Weight::Bold, 2) + 6;
    cy += ui.line_height(20, Weight::Regular) + 14;
    const int btn_h = 54;
    out.metrics.buttons_top = cy;
    out.metrics.buttons_h = btn_h;
    cy += btn_h + 20;

    int total_bottom = cy;
    if (!tile.age_rating.empty() || !tile.genre.empty()) {
        total_bottom = std::max(total_bottom, cm.header_bottom + 54 + 132);
    }
    const int about_w = tile.description.empty() ? 0 : (cw * 54 / 100);
    const int panel_pad = 16;
    if (!tile.description.empty()) {
        const int head_h = ui.line_height(21, Weight::Bold) + 8;
        const int desc_h = measure_wrapped_block_h(ui, tile.description, 17, about_w - 2 * panel_pad, 4,
                                                   Weight::Regular, out.about_max_lines);
        total_bottom = std::max(total_bottom, cy + panel_pad * 2 + head_h + desc_h + 10);
    }
    out.caps = collect_detail_capabilities(tile, true);
    if (!out.caps.empty()) {
        const int cap_x = tile.description.empty() ? M : (M + about_w + 18);
        const int cap_w = std::max(140, right - cap_x);
        const int head_h = ui.line_height(21, Weight::Bold) + 10;
        const int pills_h = measure_capability_pills_h(ui, out.caps, std::max(100, cap_w - 2 * panel_pad),
                                                       15, 34, 24, 8);
        total_bottom = std::max(total_bottom, cy + panel_pad * 2 + head_h + pills_h + 10);
    }
    out.metrics.content_h = std::max(0, total_bottom - out.metrics.content_top);
    out.metrics.max_scroll_px = std::max(0, total_bottom - out.metrics.view_bottom);
    return out;
}

}  // namespace

DetailScrollMetrics detail_scroll_metrics(Ui &ui, const GameDetailState &d) {
    return compute_portable_detail_layout(ui, d).metrics;
}

void game_detail(Ui &ui, const GameDetailState &d, MotionState *motion, double t, const Shell *shell) {
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const bool is_portrait = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait);
    const bool is_phone_land = (mode == LayoutMode::PhoneLandscape);
    const TitleTile &tile = d.tile;
    const MotionTier tier = motion ? motion->tier : MotionTier::Fluid;
    const bool fluid = motion && motion->is_fluid(t);
    const bool allows_fade = motion && motion->allows_fade(t);
    const float page_p = motion ? motion->detail_enter_progress(t) : 1.0f;
    const float focus_p = fluid ? motion->focus_progress(t) : 1.0f;

    stage_bg(ui);

    const bool modal = shell && (shell->overlay != Overlay::None || shell->confirm != kConfirmNone);
    if (d.loading) {
        if (modal) ui.set_hover_enabled(false);
        draw_detail_loading(ui, shell, t, tier);
        if (modal) {
            ui.set_hover_enabled(true);
            const float op = (motion && shell->confirm == kConfirmNone) ? motion->overlay_progress(t) : 1.0f;
            draw_shell_overlay(ui, *shell, t, op, tier);
        }
        return;
    }

    if (is_portrait || is_phone_land) {
        const ShellChromeMetrics cm = shell_chrome_metrics(ui);
        const PortableDetailLayout plo = compute_portable_detail_layout(ui, d);
        const DetailScrollMetrics &dm = plo.metrics;
        const int eff_scroll_px = std::clamp(d.scroll_px, 0, dm.max_scroll_px);
        const bool phone_port = (mode == LayoutMode::PhonePortrait);
        const int M = cm.margin_x + safe.left;
        const int right = W - cm.margin_x - safe.right;
        const int cw = std::max(320, right - M);
        const int clip_top = dm.content_top;
        const int clip_bottom = content_bottom_y(ui);
        const bool header_owns_focus = shell && shell->header_focused;
        const bool playable = tile.badges.cloud_playable;
        const std::string play_label = playable ? std::string(T("Play with cloud")) : std::string(T("Requires purchase"));
        const std::string fav_label_off = T("Favorite");
        const std::string fav_label_on = T("Favorited");
        const std::string &fav_label = tile.favorite ? fav_label_on : fav_label_off;
        const std::string back_label = T("Back");
        const bool play_focused = !header_owns_focus && !modal && d.focus == detail_focus::kPlay;
        const bool fav_focused = !header_owns_focus && !modal && d.focus == detail_focus::kFavorite;
#if defined(XC_ENABLE_GOOGLE_CAST) && XC_ENABLE_GOOGLE_CAST
        const bool show_cast = playable && d.supports_google_cast && (mode != LayoutMode::Tv);
        const bool cast_focused = show_cast && !header_owns_focus && !modal && d.focus == detail_focus::kCast;
#else
        const bool show_cast = false;
        const bool cast_focused = false;
#endif
        const std::string title = tile.name.empty() ? std::string(T("Cloud game")) : tile.name;

        SDL_Texture *bg = tile.hero_art ? tile.hero_art : tile.art;
        if (is_portrait) {
            // Scrollable vertical portrait layout: 16:9 top hero -> Title -> Badges -> Full-width Play CTA
            // -> Favorite/Back -> Rating card row -> About -> Capabilities pills.
            const int hero_h = plo.hero_h;
            const int hero_y = -eff_scroll_px;
            {
                ScopedClipRect hero_clip(ui, 0, 0, W, std::max(0, clip_bottom));
                if (bg && hero_y + hero_h > 0) {
                    const float art_alpha =
                        allows_fade ? motion->art_fades.sample(reinterpret_cast<uintptr_t>(bg), t, tier)
                                    : 1.0f;
                    ds::cover_image(ui, bg, 0, hero_y, W, hero_h, 0, art_alpha, t, tier, kStage,
                                    Icon::Cloud);
                    ui.vertical_scrim(0, 0, W, 160, 0.0f, 0.55f, 1.0f, 195, 95, 0);
                    ui.vertical_scrim(0, hero_y + hero_h * 40 / 100, W, hero_h * 60 / 100 + 2, 0.0f,
                                      0.58f, 1.0f, 0, 170, 255);
                } else if (!bg) {
                    ui.radial_wash(0, hero_y, W, hero_h + 120, 0.50f, 0.30f, 0.60f, 0.65f,
                                   kHomeAmbientDefault);
                }
            }
            if (eff_scroll_px > 0) {
                ui.vertical_scrim(0, 0, W, clip_top + 20, 0.0f, 0.72f, 1.0f, 245, 220, 0);
            }

            if (modal) ui.set_hover_enabled(false);

            {
                ScopedClipRect body_clip(ui, 0, clip_top, W, std::max(0, clip_bottom - clip_top));
                int cy = plo.start_cy - eff_scroll_px;
                cy = draw_wrapped(ui, title, M, cy, plo.title_fs, cw, 4, kText, Weight::Bold, Align::Left, 2);
                cy += 8;

                // Publisher + Badge + Ownership
                {
                    int mx = M;
                    const int pub_fs = phone_port ? 19 : kTypeBody;
                    const int lh = ui.line_height(pub_fs, Weight::Regular);
                    if (!tile.publisher.empty()) {
                        mx += fit_text_raw(ui, tile.publisher, mx, cy, pub_fs, 14, cw * 52 / 100,
                                           kTextSoft, Weight::Regular) + 12;
                    }
                    const int bh = 24;
                    const int by = cy + (lh - bh) / 2;
                    if (tile.badges.game_pass) {
                        mx += draw_styled_badge(ui, BadgeStyle::GamePass, "GAME PASS", mx, by, bh) + 10;
                    } else if (tile.badges.ea_play) {
                        mx += draw_styled_badge(ui, BadgeStyle::EaPlay, "EA Play", mx, by, bh) + 10;
                    } else if (tile.badges.ubisoft_plus) {
                        mx += draw_styled_badge(ui, BadgeStyle::UbisoftPlus, "U+", mx, by, bh) + 10;
                    }
                    const int rem_w = right - mx;
                    if (rem_w > 80) {
                        const Color own_col{191, 240, 176, 255};
                        if (!tile.badges.cloud_playable) {
                            const std::string req_label = T("Requires purchase");
                            const int pad_x = 10;
                            const int pw = std::min(rem_w, std::max(bh, ui.measure_raw(req_label, kTypeBadge, Weight::Bold) + 2 * pad_x));
                            const int inner_pad = std::min(pad_x, std::max(0, (pw - 4) / 2));
                            ui.rounded(mx, by, pw, bh, bh / 2, alpha(kDanger, 68));
                            fit_text_raw(ui, req_label, mx + pw / 2, vcenter(ui, by, bh, kTypeBadge, Weight::Bold),
                                         kTypeBadge, 11, std::max(1, pw - 2 * inner_pad), kDangerText, Weight::Bold,
                                         Align::Center);
                        } else if (tile.badges.game_pass) {
                            fit_text_raw(ui, T("Included with Game Pass"), mx, cy, pub_fs, 13, rem_w, own_col,
                                         Weight::Bold);
                        } else if (tile.badges.owned) {
                            fit_text_raw(ui, T("Owned"), mx, cy, pub_fs, 13, rem_w, own_col, Weight::Bold);
                        } else if (tile.badges.free_to_play) {
                            fit_text_raw(ui, T("Free to play"), mx, cy, pub_fs, 13, rem_w, own_col, Weight::Bold);
                        }
                    }
                    cy += lh + 8;
                }

                // Compact Metadata strip
                {
                    int mx = M;
                    const int meta_fs = phone_port ? 16 : kTypeMeta;
                    const int lh = ui.line_height(meta_fs, Weight::Regular);
                    const int icy = cy + lh / 2;
                    if (tile.supported_language_count > 0) {
                        char lang_buf[64];
                        snprintf(lang_buf, sizeof lang_buf, "%d %s", tile.supported_language_count,
                                 T(tile.supported_language_count == 1 ? "language" : "languages"));
                        ui.icon(Icon::Globe, mx + 9, icy, 18, muted_color(ui));
                        mx += 24;
                        mx += fit_text_raw(ui, lang_buf, mx, cy, meta_fs, 13, 200, muted_color(ui), Weight::Regular) + 18;
                    }
                    const std::string total_played = format_total_playtime_ui(d.total_playtime_minutes);
                    const std::string rel_played = format_relative_played_ui(tile.last_played_epoch, d.now_epoch);
                    const std::string time_str = !total_played.empty() ? total_played : rel_played;
                    if (!time_str.empty() && mx < right - 100) {
                        ui.icon(Icon::Clock, mx + 9, icy, 18, muted_color(ui));
                        mx += 24;
                        fit_text_raw(ui, time_str, mx, cy, meta_fs, 13, right - mx, muted_color(ui), Weight::Regular);
                    }
                    cy += lh + 18;
                }

                // Full-width native pill Play CTA (58px on Phone) + secondary pill actions underneath
                const int play_h = phone_port ? 58 : 66;
                const int sec_h = phone_port ? 50 : 56;
                const int play_fs = phone_port ? 21 : 23;
                const int sec_fs = phone_port ? 18 : 20;
                const detail_layout::Rect play_r{M, cy, cw, play_h};
                draw_detail_button(ui, play_r, hit::kDetailPlay, play_label, playable ? Icon::Play : Icon::Warning,
                                   true, play_focused, playable, !playable, fluid, focus_p, false,
                                   clip_top, clip_bottom, kRadiusPill, play_fs);
                cy += play_h + 12;
                if (!playable) {
                    const int bw = (cw - 12) / 2;
                    draw_detail_button(ui, {M, cy, bw, sec_h}, hit::kDetailFavorite, fav_label,
                                       tile.favorite ? Icon::Star : Icon::StarOutline, true, fav_focused, false,
                                       false, fluid, focus_p, tile.favorite, clip_top, clip_bottom,
                                       kRadiusPill, sec_fs);
                    draw_detail_button(ui, {M + bw + 12, cy, cw - bw - 12, sec_h}, hit::kDetailBack, back_label,
                                       Icon::ChevronLeft, false,
                                       !header_owns_focus && !modal && d.focus == detail_focus::kBack, false,
                                       false, fluid, focus_p, false, clip_top, clip_bottom,
                                       kRadiusPill, sec_fs);
                } else if (show_cast) {
                    const int bw = (cw - 12) / 2;
                    draw_detail_button(ui, {M, cy, bw, sec_h}, hit::kDetailFavorite, fav_label,
                                       tile.favorite ? Icon::Star : Icon::StarOutline, true, fav_focused, false,
                                       false, fluid, focus_p, tile.favorite, clip_top, clip_bottom,
                                       kRadiusPill, sec_fs);
                    draw_detail_button(ui, {M + bw + 12, cy, cw - bw - 12, sec_h}, hit::kDetailCast,
                                       T("Cast"), Icon::Cast, true, cast_focused, false, false, fluid,
                                       focus_p, false, clip_top, clip_bottom, kRadiusPill, sec_fs);
                } else {
                    draw_detail_button(ui, {M, cy, cw, sec_h}, hit::kDetailFavorite, fav_label,
                                       tile.favorite ? Icon::Star : Icon::StarOutline, true, fav_focused, false,
                                       false, fluid, focus_p, tile.favorite, clip_top, clip_bottom,
                                       kRadiusPill, sec_fs);
                }
                cy += sec_h + 20;

                // Compact grouped Rating & Genre card
                if (!tile.age_rating.empty() || !tile.genre.empty() || !tile.badges.cloud_playable) {
                    const int rh = phone_port ? 84 : 96;
                    if (cy + rh > clip_top && cy < clip_bottom) {
                        ui.rounded(M, cy, cw, rh, kRadiusCard, kCard);
                        ui.rounded_outline(M, cy, cw, rh, kRadiusCard, 1, Color{255, 255, 255, 26});
                        int rx = M + 16;
                        if (!tile.age_rating.empty()) {
                            const int bw = phone_port ? 68 : 80;
                            const int bh = phone_port ? 52 : 62;
                            ui.rounded(rx, cy + (rh - bh) / 2, bw, bh, 10, Color{214, 38, 44, 255});
                            fit_text_raw(ui, tile.age_rating, rx + bw / 2,
                                         vcenter(ui, cy + (rh - bh) / 2, bh, 18, Weight::Bold), 18, 12,
                                         bw - 10, kText, Weight::Bold, Align::Center);
                            rx += bw + 14;
                        }
                        const int rw = right - 16 - rx;
                        if (!tile.age_rating.empty()) {
                            fit_text_raw(ui, tile.age_rating, rx, cy + 16, phone_port ? 19 : kTypeBody, 15,
                                         rw, kText, Weight::Bold);
                        }
                        if (!tile.genre.empty()) {
                            fit_text_raw(ui, tile.genre, rx, cy + (tile.age_rating.empty() ? 30 : 46),
                                         phone_port ? 16 : kTypeMeta, 13, rw, muted_color(ui), Weight::Regular);
                        }
                    }
                    cy += rh + 16;
                }

                // Grouped About card
                const int card_pad = phone_port ? 18 : 22;
                const int section_fs = phone_port ? 21 : kTypeSection;
                const int body_fs = phone_port ? 18 : kTypeBody;
                if (!tile.description.empty()) {
                    const int head_h = ui.line_height(section_fs, Weight::Bold) + 8;
                    const int desc_h = measure_wrapped_block_h(ui, tile.description, body_fs,
                                                               cw - 2 * card_pad, 5, Weight::Regular,
                                                               plo.about_max_lines);
                    const int card_h = card_pad * 2 + head_h + desc_h;
                    if (cy + card_h > clip_top && cy < clip_bottom) {
                        ui.rounded(M, cy, cw, card_h, kRadiusCard, kCard);
                        ui.rounded_outline(M, cy, cw, card_h, kRadiusCard, 1, Color{255, 255, 255, 26});
                        ui.text(T("About"), M + card_pad, cy + card_pad, section_fs, kText, Weight::Bold);
                        draw_wrapped(ui, tile.description, M + card_pad, cy + card_pad + head_h, body_fs,
                                     cw - 2 * card_pad, 5, muted_color(ui), Weight::Regular, Align::Left,
                                     plo.about_max_lines);
                    }
                    cy += card_h + 16;
                }

                // Grouped Capabilities card
                if (!plo.caps.empty()) {
                    const int cap_fs = phone_port ? 16 : kTypeMeta;
                    const int pill_h = phone_port ? 36 : 44;
                    const int pill_pad_x = phone_port ? 26 : 34;
                    const int pill_gap = 8;
                    const int inner_w = cw - 2 * card_pad;
                    const int head_h = ui.line_height(section_fs, Weight::Bold) + 12;
                    const int pills_h = measure_capability_pills_h(ui, plo.caps, inner_w, cap_fs, pill_h,
                                                                   pill_pad_x, pill_gap);
                    const int card_h = card_pad * 2 + head_h + pills_h;
                    if (cy + card_h > clip_top && cy < clip_bottom) {
                        ui.rounded(M, cy, cw, card_h, kRadiusCard, kCard);
                        ui.rounded_outline(M, cy, cw, card_h, kRadiusCard, 1, Color{255, 255, 255, 26});
                        ui.text(T("Capabilities"), M + card_pad, cy + card_pad, section_fs, kText, Weight::Bold);
                        int px = M + card_pad;
                        int py = cy + card_pad + head_h;
                        const int max_x = M + card_pad + inner_w;
                        for (const std::string &cap : plo.caps) {
                            const int tw = ui.measure_raw(cap, cap_fs, Weight::Bold);
                            const int pw = std::min(inner_w, tw + pill_pad_x);
                            if (px + pw > max_x && px > M + card_pad) {
                                px = M + card_pad;
                                py += pill_h + pill_gap;
                            }
                            if (py + pill_h > clip_top && py < clip_bottom) {
                                ui.rounded(px, py, pw, pill_h, kRadiusPill, Color{42, 46, 52, 210});
                                ui.rounded_outline(px, py, pw, pill_h, kRadiusPill, 1, Color{255, 255, 255, 26});
                                fit_text_raw(ui, cap, px + pw / 2, vcenter(ui, py, pill_h, cap_fs, Weight::Bold),
                                             cap_fs, 12, pw - 16, kTextSoft, Weight::Bold, Align::Center);
                            }
                            px += pw + pill_gap;
                        }
                    }
                }
            }
            if (dm.max_scroll_px > 0) {
                const int sb_x = std::min(W - safe.right - 8, right + 8);
                draw_slim_scrollbar(ui, sb_x, clip_top + 8, std::max(40, clip_bottom - clip_top - 16),
                                    dm.viewport_h, dm.viewport_h + dm.max_scroll_px, eff_scroll_px);
            }
        } else {
            // Scrollable PhoneLandscape (H = 720): full-bleed backdrop + sleek native pill CTAs & cards.
            const int card_w_r = std::min(360, cw * 28 / 100);
            const int card_x = right - card_w_r;
            if (bg) {
                const float art_alpha =
                    allows_fade ? motion->art_fades.sample(reinterpret_cast<uintptr_t>(bg), t, tier) : 1.0f;
                ds::cover_image(ui, bg, W / 5, 0, W - W / 5, H, 0, art_alpha, t, tier, kStage, Icon::Cloud);
                ui.horizontal_scrim(0, 0, W * 72 / 100, H, kStage, 0.22f, 0.58f, 1.0f, 255, 200, 0);
                ui.vertical_scrim(0, H / 3, W, H - H / 3, 0.0f, 0.58f, 0.92f, 0, 175, 255);
                ui.vertical_scrim(0, 0, W, 100, 0.0f, 0.55f, 1.0f, 185, 85, 0);
            } else {
                ui.radial_wash(0, 0, W, H, 0.65f, 0.25f, 0.50f, 0.65f, kHomeAmbientDefault);
            }
            if (eff_scroll_px > 0) {
                ui.vertical_scrim(0, 0, W, clip_top + 16, 0.0f, 0.72f, 1.0f, 240, 210, 0);
            }
            if (modal) ui.set_hover_enabled(false);

            {
                ScopedClipRect body_clip(ui, 0, clip_top, W, std::max(0, clip_bottom - clip_top));
                int cy = plo.start_cy - eff_scroll_px;
                const int left_w = std::max(320, card_x - M - 28);
                cy = draw_wrapped(ui, title, M, cy, plo.title_fs, left_w, 4, kText, Weight::Bold, Align::Left, 2) + 6;

                // Publisher + badge
                {
                    int mx = M;
                    const int lh = ui.line_height(20, Weight::Regular);
                    if (!tile.publisher.empty()) {
                        mx += fit_text_raw(ui, tile.publisher, mx, cy, 20, 14, left_w * 52 / 100,
                                           kTextSoft, Weight::Regular) + 12;
                    }
                    const int bh = 24, by = cy + (lh - bh) / 2;
                    if (tile.badges.game_pass) {
                        mx += draw_styled_badge(ui, BadgeStyle::GamePass, "GAME PASS", mx, by, bh) + 10;
                    } else if (tile.badges.ea_play) {
                        mx += draw_styled_badge(ui, BadgeStyle::EaPlay, "EA Play", mx, by, bh) + 10;
                    } else if (tile.badges.ubisoft_plus) {
                        mx += draw_styled_badge(ui, BadgeStyle::UbisoftPlus, "U+", mx, by, bh) + 10;
                    }
                    if (tile.badges.game_pass && left_w - (mx - M) > 90) {
                        fit_text_raw(ui, T("Included with Game Pass"), mx, cy, 20, 14,
                                     left_w - (mx - M), Color{191, 240, 176, 255}, Weight::Bold);
                    }
                    cy += lh + 14;
                }

                // Native pill action buttons row (h = 54px)
                const int btn_h = 54, btn_gap = 12;
                int play_w = std::min(320, left_w * (show_cast ? 44 : 52) / 100);
                int third_w = show_cast ? std::clamp(left_w * 24 / 100, 136, 196)
                                        : (playable ? 0 : 132);
                int fav_w = std::min(220, std::max(132, left_w - play_w - btn_gap -
                                                            (third_w > 0 ? third_w + btn_gap : 0)));
                const int back_w = std::max(104, left_w - play_w - fav_w - 2 * btn_gap);
                if (show_cast) {
                    const int total = play_w + fav_w + third_w + 2 * btn_gap;
                    if (total > left_w) {
                        const int avail = std::max(260, left_w - 2 * btn_gap);
                        const int sum = play_w + fav_w + third_w;
                        play_w = std::max(108, play_w * avail / sum);
                        fav_w = std::max(92, fav_w * avail / sum);
                        third_w = std::max(80, avail - play_w - fav_w);
                    }
                }
                const detail_layout::ActionButtons btns =
                    detail_layout::compute_buttons(M, cy, play_w, fav_w, show_cast ? third_w : back_w,
                                                   btn_h, btn_gap);
                draw_detail_button(ui, btns.play, hit::kDetailPlay, play_label, playable ? Icon::Play : Icon::Warning,
                                   true, play_focused, playable, !playable, fluid, focus_p, false,
                                   clip_top, clip_bottom, kRadiusPill, 20);
                draw_detail_button(ui, btns.favorite, hit::kDetailFavorite, fav_label,
                                   tile.favorite ? Icon::Star : Icon::StarOutline, true, fav_focused, false, false,
                                   fluid, focus_p, tile.favorite, clip_top, clip_bottom, kRadiusPill, 18);
                if (show_cast) {
                    draw_detail_button(ui, btns.back, hit::kDetailCast, T("Cast"), Icon::Cast, true,
                                       cast_focused, false, false, fluid, focus_p, false, clip_top,
                                       clip_bottom, kRadiusPill, 18);
                } else if (!playable) {
                    draw_detail_button(ui, btns.back, hit::kDetailBack, back_label, Icon::ChevronLeft, false,
                                       !header_owns_focus && !modal && d.focus == detail_focus::kBack, false,
                                       false, fluid, focus_p, false, clip_top, clip_bottom, kRadiusPill, 18);
                }
                cy += btn_h + 20;

                // Right rating card scrolled with body
                if (!tile.age_rating.empty() || !tile.genre.empty()) {
                    const int ry_card = cm.header_bottom + 54 - eff_scroll_px;
                    const int rh_card = 132;
                    if (ry_card + rh_card > clip_top && ry_card < clip_bottom) {
                        ui.rounded(card_x, ry_card, card_w_r, rh_card, kRadiusCard, Color{19, 21, 22, 208});
                        ui.rounded_outline(card_x, ry_card, card_w_r, rh_card, kRadiusCard, 1,
                                           Color{255, 255, 255, 28});
                        int rx = card_x + 18;
                        if (!tile.age_rating.empty()) {
                            const int bw = 76, bh = 66;
                            ui.rounded(rx, ry_card + (rh_card - bh) / 2, bw, bh, 10, Color{214, 38, 44, 255});
                            fit_text_raw(ui, tile.age_rating, rx + bw / 2,
                                         vcenter(ui, ry_card + (rh_card - bh) / 2, bh, 19, Weight::Bold),
                                         19, 12, bw - 10, kText, Weight::Bold, Align::Center);
                            rx += bw + 14;
                        }
                        const int rw = card_x + card_w_r - 16 - rx;
                        if (!tile.age_rating.empty()) {
                            fit_text_raw(ui, tile.age_rating, rx, ry_card + 28, 20, 14, rw, kText,
                                         Weight::Bold);
                        }
                        if (!tile.genre.empty()) {
                            draw_wrapped(ui, tile.genre, rx, ry_card + 58, 16, rw, 4, muted_color(ui),
                                         Weight::Regular, Align::Left, 2);
                        }
                    }
                }

                // Lower row: grouped About (left) + grouped Capabilities (right)
                const int about_w = tile.description.empty() ? 0 : (cw * 54 / 100);
                const int panel_pad = 16;
                if (!tile.description.empty()) {
                    const int head_h = ui.line_height(21, Weight::Bold) + 8;
                    const int desc_h = measure_wrapped_block_h(ui, tile.description, 17,
                                                               about_w - 2 * panel_pad, 4,
                                                               Weight::Regular, plo.about_max_lines);
                    const int card_h = panel_pad * 2 + head_h + desc_h;
                    if (cy + card_h > clip_top && cy < clip_bottom) {
                        ui.rounded(M, cy, about_w, card_h, kRadiusCard, Color{22, 24, 28, 220});
                        ui.rounded_outline(M, cy, about_w, card_h, kRadiusCard, 1, Color{255, 255, 255, 24});
                        ui.text(T("About"), M + panel_pad, cy + panel_pad, 21, kText, Weight::Bold);
                        draw_wrapped(ui, tile.description, M + panel_pad, cy + panel_pad + head_h, 17,
                                     about_w - 2 * panel_pad, 4, muted_color(ui), Weight::Regular,
                                     Align::Left, plo.about_max_lines);
                    }
                }
                if (!plo.caps.empty()) {
                    const int cap_x = tile.description.empty() ? M : (M + about_w + 18);
                    const int cap_w = std::max(140, right - cap_x);
                    const int inner_w = std::max(100, cap_w - 2 * panel_pad);
                    const int head_h = ui.line_height(21, Weight::Bold) + 10;
                    const int pill_h = 34, pill_gap = 8;
                    const int pills_h = measure_capability_pills_h(ui, plo.caps, inner_w, 15, pill_h, 24,
                                                                   pill_gap);
                    const int card_h = panel_pad * 2 + head_h + pills_h;
                    if (cy + card_h > clip_top && cy < clip_bottom) {
                        ui.rounded(cap_x, cy, cap_w, card_h, kRadiusCard, Color{22, 24, 28, 220});
                        ui.rounded_outline(cap_x, cy, cap_w, card_h, kRadiusCard, 1, Color{255, 255, 255, 24});
                        ui.text(T("Capabilities"), cap_x + panel_pad, cy + panel_pad, 21, kText, Weight::Bold);
                        int px = cap_x + panel_pad;
                        int py = cy + panel_pad + head_h;
                        const int max_x = cap_x + panel_pad + inner_w;
                        for (const std::string &cap : plo.caps) {
                            const int tw = ui.measure_raw(cap, 15, Weight::Bold);
                            const int pw = std::min(inner_w, tw + 24);
                            if (px + pw > max_x && px > cap_x + panel_pad) {
                                px = cap_x + panel_pad;
                                py += pill_h + pill_gap;
                            }
                            if (py + pill_h > clip_top && py < clip_bottom) {
                                ui.rounded(px, py, pw, pill_h, kRadiusPill, Color{42, 46, 52, 210});
                                ui.rounded_outline(px, py, pw, pill_h, kRadiusPill, 1, Color{255, 255, 255, 26});
                                fit_text_raw(ui, cap, px + pw / 2, vcenter(ui, py, pill_h, 15, Weight::Bold),
                                             15, 11, pw - 14, kTextSoft, Weight::Bold, Align::Center);
                            }
                            px += pw + pill_gap;
                        }
                    }
                }
            }
            if (dm.max_scroll_px > 0) {
                const int sb_x = std::min(W - safe.right - 8, right + 8);
                draw_slim_scrollbar(ui, sb_x, clip_top + 8, std::max(40, clip_bottom - clip_top - 16),
                                    dm.viewport_h, dm.viewport_h + dm.max_scroll_px, eff_scroll_px);
            }
        }

        if (shell) draw_header(ui, *shell, 0);
        if (page_p < 0.999f) {
            const int veil_a = std::clamp(static_cast<int>(std::lround((1.0f - page_p) * 190.0f)), 0, 255);
            if (veil_a > 0) ui.fill(0, 0, W, H, alpha(kStage, veil_a));
        }
        if (modal) {
            ui.set_hover_enabled(true);
            const float op = (motion && shell->confirm == kConfirmNone) ? motion->overlay_progress(t) : 1.0f;
            draw_shell_overlay(ui, *shell, t, op, tier);
        }
        return;
    }

    const int M = kMargin + safe.left;
    const int right = W - kMargin - safe.right;
    const int cw = std::max(320, right - M);
    const int card_w_r = std::min(421, cw / 3);
    const int card_x = right - card_w_r;
    const DetailTvVerticalLayout dv = compute_detail_tv_vertical_layout(H);

    // 1. Full-bleed hero artwork + dual smooth scrims blending into #060709.
    SDL_Texture *bg = tile.hero_art ? tile.hero_art : tile.art;
    if (bg) {
        const float art_alpha =
            allows_fade ? motion->art_fades.sample(reinterpret_cast<uintptr_t>(bg), t, tier) : 1.0f;
        const int hero_x = std::min(320, W / 6);
        const int scrim_w = std::min(1360, W * 71 / 100);
        ds::cover_image(ui, bg, hero_x, 0, W - hero_x, std::min(900, H), 0, art_alpha, t, tier, kStage, Icon::Cloud);
        ui.horizontal_scrim(0, 0, scrim_w, std::min(960, H), kStage, 0.22f, 0.56f, 1.0f, 255, 200, 0);
        const int vscrim_y = std::min(320, H / 3);
        ui.vertical_scrim(0, vscrim_y, W, std::max(1, H - vscrim_y), 0.0f, 0.55f, 0.90f, 0, 165, 255);
        ui.vertical_scrim(0, 0, W, 180, 0.0f, 0.55f, 1.0f, 185, 90, 0);
    } else {
        ui.radial_wash(0, 0, W, std::min(920, H), 0.65f, 0.25f, 0.50f, 0.65f, kHomeAmbientDefault);
    }

    if (modal) ui.set_hover_enabled(false);

    // 2. Hero H1 title: 96px Bold bottom-aligned above publisher row (y=456 at 1080p), up to 2 lines.
    const std::string title = tile.name.empty() ? std::string(T("Cloud game")) : tile.name;
    const int title_w = std::min(1180, std::max(320, card_x - M - 40));
    int title_fs = std::min(kTypeDisplay, dv.max_title_fs);
    auto h1_lines = wrap_lines(ui, title, title_fs, title_w, Weight::Bold);
    if (h1_lines && h1_lines->size() > 2) {
        title_fs = std::min(76, dv.max_title_fs);
        h1_lines = wrap_lines(ui, title, title_fs, title_w, Weight::Bold);
    }
    if (h1_lines && h1_lines->size() > 2) {
        title_fs = 64;
        h1_lines = wrap_lines(ui, title, title_fs, title_w, Weight::Bold);
    }
    const int shown_h1 = std::min<int>(2, h1_lines ? static_cast<int>(h1_lines->size()) : 1);
    const int title_lh = ui.line_height(title_fs, Weight::Bold);
    const int title_gap = 6;
    const int title_block_h = shown_h1 * title_lh + std::max(0, shown_h1 - 1) * title_gap;
    const int title_y = std::max(H < 1080 ? 140 : 150, dv.title_bottom_y - title_block_h);
    draw_wrapped(ui, title, M, title_y, title_fs, title_w, title_gap, kText, Weight::Bold, Align::Left, 2);

    // 3. Publisher + monochrome subscription badge + ownership label (y=456 at 1080p).
    {
        int mx = M;
        const int my = dv.publisher_y;
        if (!tile.publisher.empty()) {
            const int mw =
                fit_text_raw(ui, tile.publisher, mx, my, kTypeTitle, 18, 620, kText, Weight::Regular);
            mx += mw + 18;
        }
        const int bh = 26;
        const int by = my + (ui.line_height(kTypeTitle, Weight::Regular) - bh) / 2;
        if (tile.badges.game_pass) {
            mx += draw_styled_badge(ui, BadgeStyle::GamePass, "GAME PASS", mx, by, bh) + 14;
        } else if (tile.badges.ea_play) {
            mx += draw_styled_badge(ui, BadgeStyle::EaPlay, "EA Play", mx, by, bh) + 14;
        } else if (tile.badges.ubisoft_plus) {
            mx += draw_styled_badge(ui, BadgeStyle::UbisoftPlus, "U+", mx, by, bh) + 14;
        }
        const Color own_col{191, 240, 176, 255};
        if (!tile.badges.cloud_playable) {
            const std::string req_label = T("Requires purchase");
            const int pad_x = 11;
            const int max_pill_w = std::max(80, card_x - 24 - mx);
            const int pw = std::min(max_pill_w,
                                    std::max(bh, ui.measure_raw(req_label, kTypeBadge, Weight::Bold) + 2 * pad_x));
            const int inner_pad = std::min(pad_x, std::max(0, (pw - 4) / 2));
            ui.rounded(mx, by, pw, bh, bh / 2, alpha(kDanger, 68));
            fit_text_raw(ui, req_label, mx + pw / 2, vcenter(ui, by, bh, kTypeBadge, Weight::Bold),
                         kTypeBadge, 11, std::max(1, pw - 2 * inner_pad), kDangerText, Weight::Bold,
                         Align::Center);
        } else if (tile.badges.game_pass) {
            fit_text_raw(ui, T("Included with Game Pass"), mx, my, kTypeTitle, 18, 420, own_col,
                         Weight::Bold);
        } else if (tile.badges.owned) {
            fit_text_raw(ui, T("Owned"), mx, my, kTypeTitle, 18, 320, own_col, Weight::Bold);
        } else if (tile.badges.free_to_play) {
            fit_text_raw(ui, T("Free to play"), mx, my, kTypeTitle, 18, 320, own_col, Weight::Bold);
        } else if (tile.badges.early_access) {
            fit_text_raw(ui, T("Early access"), mx, my, kTypeTitle, 18, 320, own_col, Weight::Bold);
        }
    }

    // 4. Languages + Playtime metadata strip with Fluent Globe & Clock icons (y=508 at 1080p).
    {
        int mx = M;
        const int my = dv.meta_y;
        const int lh = ui.line_height(kTypeBody, Weight::Regular);
        const int cy = my + lh / 2;
        if (tile.supported_language_count > 0) {
            char lang_buf[64];
            snprintf(lang_buf, sizeof lang_buf, "%d %s", tile.supported_language_count,
                     T(tile.supported_language_count == 1 ? "language" : "languages"));
            ui.icon(Icon::Globe, mx + 12, cy, 24, muted_color(ui));
            mx += 32;
            const int lw =
                fit_text_raw(ui, lang_buf, mx, my, kTypeBody, 16, 280, muted_color(ui), Weight::Regular);
            mx += lw + 28;
        }
        const std::string total_played = format_total_playtime_ui(d.total_playtime_minutes);
        const std::string rel_played = format_relative_played_ui(tile.last_played_epoch, d.now_epoch);
        const std::string time_str = !total_played.empty() ? total_played : rel_played;
        if (!time_str.empty()) {
            ui.icon(Icon::Clock, mx + 12, cy, 24, muted_color(ui));
            mx += 32;
            const int tw =
                fit_text_raw(ui, time_str, mx, my, kTypeBody, 16, 360, muted_color(ui), Weight::Regular);
            mx += tw + 28;
        }
        if (tile.capabilities.cloud_saves && mx < card_x - 80) {
            ui.icon(Icon::Cloud, mx + 12, cy, 22, muted_color(ui));
            mx += 30;
            fit_text_raw(ui, T("Cloud Saves"), mx, my, kTypeBody, 16, card_x - 40 - mx, muted_color(ui),
                         Weight::Regular);
        }
    }

    // 5. Primary CTA [80, 574, 458, 95] (#008746) + secondary Favorite toggle (+ Back when unavailable).
    const bool header_owns_focus = shell && shell->header_focused;
    const bool playable = tile.badges.cloud_playable;
    const std::string play_label = playable ? std::string(T("Play with cloud")) : std::string(T("Requires purchase"));
    const std::string fav_label_off = T("Favorite");
    const std::string fav_label_on = T("Favorited");
    const std::string &fav_label = tile.favorite ? fav_label_on : fav_label_off;
    const std::string back_label = T("Back");
    const int fav_text_w = std::max(ui.measure_raw(fav_label_off, kTypeTitle, Weight::Bold),
                                    ui.measure_raw(fav_label_on, kTypeTitle, Weight::Bold));
    const int fav_w = std::clamp(fav_text_w + 24 + 12 + 56, 232, 340);
    const bool has_rating_card = !tile.age_rating.empty() || !tile.genre.empty() || !tile.badges.cloud_playable;
    constexpr int kBtnGap = 16;
    const int max_row_w = has_rating_card ? std::max(320, card_x - M - 32) : cw;
    int play_w = std::min(458, std::max(280, cw / 3));
    int fav_w_clamped = std::min(fav_w, std::max(180, cw / 4));
    int back_w = std::min(220, std::max(140, cw / 6));
    const bool play_focused = !header_owns_focus && !modal && d.focus == detail_focus::kPlay;
    const bool fav_focused = !header_owns_focus && !modal && d.focus == detail_focus::kFavorite;
#if defined(XC_ENABLE_GOOGLE_CAST) && XC_ENABLE_GOOGLE_CAST
    const bool show_cast = playable && d.supports_google_cast && (mode != LayoutMode::Tv);
    const bool cast_focused = show_cast && !header_owns_focus && !modal && d.focus == detail_focus::kCast;
#else
    const bool show_cast = false;
    const bool cast_focused = false;
#endif
    if (!playable || show_cast) {
        if (show_cast) {
            const int cast_text_w = ui.measure_raw(T("Cast"), kTypeTitle, Weight::Bold);
            back_w = std::clamp(cast_text_w + 24 + 12 + 56, 180, 260);
        }
        const int gaps = 2 * kBtnGap;
        const int sum_w = play_w + fav_w_clamped + back_w;
        if (sum_w + gaps > max_row_w) {
            const int avail = std::max(240, max_row_w - gaps);
            play_w = std::max(120, play_w * avail / sum_w);
            fav_w_clamped = std::max(96, fav_w_clamped * avail / sum_w);
            back_w = std::max(84, avail - play_w - fav_w_clamped);
            if (play_w + fav_w_clamped + back_w > avail) {
                play_w = std::max(96, avail - fav_w_clamped - back_w);
            }
        }
    } else if (play_w + kBtnGap + fav_w_clamped > max_row_w) {
        const int avail = std::max(220, max_row_w - kBtnGap);
        const int sum_w = play_w + fav_w_clamped;
        play_w = std::max(120, play_w * avail / sum_w);
        fav_w_clamped = std::max(96, avail - play_w);
    }
    const detail_layout::ActionButtons btns =
        detail_layout::compute_buttons(M, dv.buttons_y, play_w, fav_w_clamped, back_w, dv.buttons_h, kBtnGap);
    draw_detail_button(ui, btns.play, hit::kDetailPlay, play_label, playable ? Icon::Play : Icon::Warning,
                       true, play_focused, playable, !playable, fluid, focus_p);
    draw_detail_button(ui, btns.favorite, hit::kDetailFavorite, fav_label,
                       tile.favorite ? Icon::Star : Icon::StarOutline, true, fav_focused, false, false,
                       fluid, focus_p, tile.favorite);
    if (show_cast) {
        draw_detail_button(ui, btns.back, hit::kDetailCast, T("Cast"), Icon::Cast, true, cast_focused,
                           false, false, fluid, focus_p);
    } else if (!playable) {
        draw_detail_button(ui, btns.back, hit::kDetailBack, back_label, Icon::ChevronLeft, false,
                           !header_owns_focus && !modal && d.focus == detail_focus::kBack, false, false,
                           fluid, focus_p);
    }

    // 6. Right-side frosted rating card anchored to right safe edge (exact [1419,478,421,191] at 1920).
    if (!tile.age_rating.empty() || !tile.genre.empty() || !tile.badges.cloud_playable) {
        const int card_y_r = dv.rating_card_y, card_h_r = dv.rating_card_h;
        ui.rounded(card_x, card_y_r, card_w_r, card_h_r, kRadiusDialog, Color{19, 21, 22, 184});
        ui.rounded_outline(card_x, card_y_r, card_w_r, card_h_r, kRadiusDialog, 1,
                           Color{255, 255, 255, 38});
        const bool has_badge = !tile.age_rating.empty();
        if (has_badge) {
            const int bw = 72, bh = 88;
            const int bx = card_x + 28;
            const int by = card_y_r + 30;
            ui.rounded(bx, by, bw, bh, 10, Color{214, 38, 44, 255});
            fit_text_raw(ui, tile.age_rating, bx + bw / 2, vcenter(ui, by, bh, 32, Weight::Bold), 32, 15,
                         bw - 10, kText, Weight::Bold, Align::Center);
        }
        const int rx = has_badge ? (card_x + 120) : (card_x + 28);
        const int rw = (card_x + card_w_r - 24) - rx;
        int ry = card_y_r + 28;
        if (has_badge) {
            fit_text_raw(ui, tile.age_rating, rx, ry, kTypeBody, 16, rw, kText, Weight::Bold);
            ry += 34;
        }
        if (!tile.genre.empty()) {
            draw_wrapped(ui, tile.genre, rx, ry, kTypeCaption, rw, 4, kText, Weight::Regular, Align::Left, 2);
            ry += 54;
        }
        if (!tile.badges.cloud_playable) {
            draw_wrapped(ui, T("Not on Cloud Gaming"), rx, ry, kTypeCaption, rw, 2, kWarning, Weight::Regular,
                         Align::Left, 2);
        } else if (has_badge) {
            draw_wrapped(ui, T("Parental control information below."), rx, std::max(ry, card_y_r + 118),
                         kTypeBadge, rw, 3, muted_color(ui), Weight::Regular, Align::Left, 2);
        }
    }

    // 7. Lower section: "About" description + XDS pill "Capabilities" chips.
    const int lower_y = dv.lower_y;
    const int about_w = tile.description.empty() ? 0 : std::min(940, cw * 53 / 100);
    if (!tile.description.empty()) {
        const int about_max_lines = std::clamp(
            max_wrapped_lines_for_height(H - 24 - (lower_y + 52),
                                         ui.line_height(kTypeTitle, Weight::Regular), 8),
            1, 4);
        ui.text(T("About"), M, lower_y, kTypeSection, kText, Weight::Bold);
        draw_wrapped(ui, tile.description, M, lower_y + 52, kTypeTitle, about_w, 8, muted_color(ui),
                     Weight::Regular, Align::Left, about_max_lines);
    }

    std::vector<std::string> caps;
    if (tile.badges.cloud_playable) caps.emplace_back(T("Cloud Gaming"));
    if (tile.capabilities.optimized_nextgen) caps.emplace_back(T("Optimized"));
    if (tile.capabilities.smart_delivery) caps.emplace_back(T("Smart Delivery"));
    if (tile.capabilities.achievements) caps.emplace_back(T("Achievements"));
    if (tile.capabilities.cloud_saves) caps.emplace_back(T("Cloud Saves"));
    if (tile.capabilities.mouse_keyboard) caps.emplace_back(T("Mouse & Keyboard"));
    if (tile.capabilities.touch_controls) caps.emplace_back(T("Touch"));
    if (!caps.empty()) {
        const int cap_x = tile.description.empty() ? M : (M + about_w + 60);
        const int cap_max_x = right;
        ui.text(T("Capabilities"), cap_x, lower_y, kTypeSection, kText, Weight::Bold);
        int px = cap_x;
        int py = lower_y + 56;
        const int pill_h = 48;
        const int pill_gap = 12;
        for (const std::string &cap : caps) {
            const int tw = ui.measure_raw(cap, kTypeBody, Weight::Bold);
            const int pw = std::min(cap_max_x - cap_x, tw + 44);
            if (px + pw > cap_max_x && px > cap_x) {
                px = cap_x;
                py += pill_h + pill_gap;
            }
            if (py + pill_h > H - 24) break;
            ui.rounded(px, py, pw, pill_h, kRadiusPill, kGlassButton);
            ui.rounded_outline(px, py, pw, pill_h, kRadiusPill, 1, kHairline);
            ui.text_raw(cap, px + pw / 2, vcenter(ui, py, pill_h, kTypeBody, Weight::Bold), kTypeBody, kText,
                        Weight::Bold, Align::Center);
            px += pw + pill_gap;
        }
    }

    // 8. Live focusable Top Shell Header drawn over hero vignette.
    if (shell) {
        draw_header(ui, *shell, 0);
    }

    if (page_p < 0.999f) {
        const int veil_a = std::clamp(static_cast<int>(std::lround((1.0f - page_p) * 190.0f)), 0, 255);
        if (veil_a > 0) ui.fill(0, 0, W, H, alpha(kStage, veil_a));
    }

    if (modal) {
        ui.set_hover_enabled(true);
        const float op = (motion && shell->confirm == kConfirmNone) ? motion->overlay_progress(t) : 1.0f;
        draw_shell_overlay(ui, *shell, t, op, tier);
    }
}

}  // namespace xs::screens
