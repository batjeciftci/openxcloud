// Internal drawing helpers shared by the split screen translation units.
// Not a public API; public screen types and entry points stay in screens.hpp.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "screens.hpp"

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

struct Hint {
    const char *key;
    const char *label;
};

struct ModalDialogSpec {
    std::string title;
    std::string body;
    std::string primary;
    std::string secondary;  // empty = single centered primary button
    Icon icon = Icon::Info;
    Color icon_color = kAccent;
    bool primary_danger = false;
    bool spinner = false;
    std::string qr_url;
    std::string qr_note;
    std::string details_title;
    std::string details;
    std::vector<std::string> body_lines;  // pre-formatted compact lines (e.g. diagnostics card)
    std::string footer_note;
};

struct PowerInfo {
    const char *label;
    Color color;
};

using WrappedLines = std::shared_ptr<const std::vector<std::string>>;

extern SDL_Texture *g_logo;
extern SDL_Texture *g_logo_mask;

const char *T(const char *english);
std::string ellipsize(Ui &ui, std::string text, int size, Weight w, int max_w);
int fit_text(Ui &ui, const std::string &s, int x, int y, int size, int min_size, int max_w, Color c, Weight w,
             Align a = Align::Left);
int fit_text_raw(Ui &ui, const std::string &s, int x, int y, int size, int min_size, int max_w, Color c, Weight w,
                 Align a = Align::Left);
int vcenter(Ui &ui, int y, int h, int size, Weight w = Weight::Regular);
int draw_wrapped(Ui &ui, const std::string &text, int x, int y, int size, int max_w, int line_gap, Color c,
                 Weight w, Align a = Align::Left, int max_lines = 2);
WrappedLines wrap_lines(Ui &ui, const std::string &text, int size, int max_w, Weight w);
int wrap_height(Ui &ui, const WrappedLines &lines, int size, int gap, Weight w);
int wrap_height(Ui &ui, const std::vector<std::string> &lines, int size, int gap, Weight w);
void draw_text_lines(Ui &ui, const WrappedLines &lines, int x, int y, int size, int gap, Color c, Weight w,
                     Align a = Align::Left);
void draw_text_lines(Ui &ui, const std::vector<std::string> &lines, int x, int y, int size, int gap, Color c,
                     Weight w, Align a = Align::Left);
std::string plain_arrow(std::string s);
void soft_shadow(Ui &ui, int x, int y, int w, int h, int strength = 120);
void stage_bg(Ui &ui);
void brand_mark(Ui &ui, int x, int y, int size);
void footer_hints(Ui &ui, const Hint *hints, int n, bool scrim = true);
std::string badge_label(const Badges &b);
enum class BadgeStyle { Neutral, GamePass, EaPlay, UbisoftPlus, Cloud, Unavailable };
BadgeStyle primary_badge_style(const Badges &b);
int draw_styled_badge(Ui &ui, BadgeStyle style, const std::string &label, int x, int y,
                      int h = scaled(24), int font_size = kTypeBadge, bool dark_tag = false);
int draw_tile_badge(Ui &ui, const Badges &b, int x, int y, int h = scaled(24), bool dark_tag = false,
                    int max_w = 0);
void draw_favorite_badge(Ui &ui, int x, int y, int w);
const char *library_sort_pill_label(LibrarySort sort);
std::string format_relative_played_ui(int64_t played_epoch, int64_t now_epoch);
std::string format_total_playtime_ui(int minutes);
std::string format_remaining_ui(int seconds);
const char *recency_bucket_label(int64_t played_epoch, int64_t now_epoch);
void draw_guide_tabs(Ui &ui, int x, int y, int w, int active_tab, bool bar_focused,
                     const char *first_label, int hit_base, bool in_stream = false,
                     int close_hit_id = hit::kGuideClose, int profile_hit_id = 0);
void draw_achievements_list(Ui &ui, const SocialListView &social, int x, int y, int w, int h);
void draw_friends_list(Ui &ui, const SocialListView &social, int x, int y, int w, int h);
int fit_optional(Ui &ui, const std::string &primary, const char *fallback, int x, int y, int size, int min_size,
                 int max_w, Color c, Weight w, Align a = Align::Left);
int play_chip(Ui &ui, int x, int y, int h = scaled(34));
void art_rounded(Ui &ui, SDL_Texture *tex, int x, int y, int w, int h, int r, Color mask_bg, Icon fallback,
                 MotionState *motion = nullptr, double t = 0.0);
void draw_modal_dialog(Ui &ui, const ModalDialogSpec &spec, int focus, double t);
void draw_confirm_modal(Ui &ui, const char *title, const std::string &body, const char *action, int focus,
                        Icon icon, bool danger);
std::string console_type_label(const std::string &type);
Icon console_type_icon(const std::string &type);
// Status-tinted OLED console card backdrop (gradient into #14161A, ambient glow, silhouette).
void console_card_backdrop(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, int r,
                           int icon_size, Color icon_color);
PowerInfo pretty_power(const Ui &ui, ConsoleStatus status);
void status_dot(Ui &ui, Color c, int cx, int cy, int r = scaled(4));
// Shared single-source chrome metrics delegated to viewport_policy.hpp.
inline ShellChromeMetrics shell_chrome_metrics(const Ui &ui) {
    return compute_shell_chrome_metrics(ui.layout_mode(), ui.width(), ui.safe_insets());
}
inline int content_bottom_y(const Ui &ui) {
    const ShellChromeMetrics m = shell_chrome_metrics(ui);
    return ui.height() - ui.safe_insets().bottom - m.bottom_bar_h;
}
struct ScopedClipRect {
    SDL_Renderer *ren = nullptr;
    bool had_clip = false;
    SDL_Rect prev{};
    ScopedClipRect(Ui &ui, int x, int y, int w, int h) : ren(ui.renderer()) {
        if (!ren) return;
        had_clip = SDL_RenderIsClipEnabled(ren) == SDL_TRUE;
        if (had_clip) SDL_RenderGetClipRect(ren, &prev);
        SDL_Rect r{x, y, std::max(0, w), std::max(0, h)};
        SDL_RenderSetClipRect(ren, &r);
    }
    ~ScopedClipRect() {
        if (!ren) return;
        SDL_RenderSetClipRect(ren, had_clip ? &prev : nullptr);
    }
};
inline bool hover_clipped(Ui &ui, int id, int x, int y, int w, int h, int clip_top, int clip_bottom) {
    const ClippedRect r = clip_hit_rect_vertical(x, y, w, h, clip_top, clip_bottom);
    if (r.empty()) return false;
    return ui.hover(id, r.x, r.y, r.w, r.h);
}
inline void draw_slim_scrollbar(Ui &ui, int x, int track_y, int track_h, int viewport_h, int content_h,
                                int scroll_px) {
    const ScrollbarMetrics sb =
        compute_scrollbar_metrics(track_y, track_h, viewport_h, content_h, scroll_px);
    if (!sb.visible) return;
    constexpr int kBarW = 4;
    ui.rounded(x, sb.track_y, kBarW, sb.track_h, kBarW / 2, alpha(kSurfaceHigh, 160));
    ui.rounded(x, sb.thumb_y, kBarW, sb.thumb_h, kBarW / 2, muted_color(ui));
}
void draw_header(Ui &ui, const Shell &sh, int active_nav);
void draw_shell_overlay(Ui &ui, const Shell &sh, double t, float overlay_progress = 1.0f,
                        MotionTier tier = MotionTier::Fluid);
void empty_panel(Ui &ui, Icon icon, const char *title, const char *line, int x, int y, int w, int h);
void home_jump_card(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                    Color base_bg, MotionState *motion = nullptr, double time_s = 0.0);
void home_jump_card_meta(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                         Color base_bg, int64_t now_epoch, MotionState *motion = nullptr, double time_s = 0.0);
void home_contents(Ui &ui, const Home &h, const Shell &sh, bool draw_hints,
                   MotionState *motion = nullptr, double t = 0.0);
void hash_mix(uint64_t &h, uint64_t v);
void hash_text(uint64_t &h, const std::string &s);
void hash_title_tile(uint64_t &h, const TitleTile &t);
void hash_console_tile(uint64_t &h, const ConsoleTile &c);
void hash_shell_header(uint64_t &h, const Shell &sh);
uint64_t backdrop_base_key(Ui &ui);
uint64_t home_backdrop_key(Ui &ui, const Home &h, const Shell &sh);
uint64_t library_backdrop_key(Ui &ui, const LibraryState &l, const Shell &sh);
uint64_t consoles_backdrop_key(Ui &ui, const ConsolesState &c, const Shell &sh);
uint64_t visual_epoch();
void draw_toggle(Ui &ui, int x, int y, bool on);

}  // namespace xs::screens
