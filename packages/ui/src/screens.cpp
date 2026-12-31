// Shared screen drawing primitives, badges, controller cues, footer hints and watermark.
#include "screens_internal.hpp"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "design_system.hpp"
#include "i18n.hpp"
#include "wrap_cache.hpp"
#include "application/text_wrap.hpp"
#include "application/time_format.hpp"

#ifndef XC_APP_VERSION
#define XC_APP_VERSION "dev"
#endif
#ifndef XC_PREVIEW_LABEL
#define XC_PREVIEW_LABEL ""
#endif

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// Shared primitives
// ---------------------------------------------------------------------------------------------
SDL_Texture *g_logo = nullptr;
SDL_Texture *g_logo_mask = nullptr;
bool g_ps_hints = false;
int g_layout_swaps = 0;
uint64_t g_visual_epoch = 1;

const char *T(const char *english) { return i18n::tr(english); }
const char *app_version() { return XC_APP_VERSION; }

std::string ellipsize(Ui &ui, std::string text, int size, Weight w, int max_w) {
    const std::string ell = "\xE2\x80\xA6";
    if (ui.measure_raw_uncached(text, size, w) <= max_w) return text;
    std::vector<size_t> boundaries{0};
    for (size_t p = 0; p < text.size();) {
        p += application::utf8_first_codepoint_size(text, p);
        boundaries.push_back(p);
    }
    size_t lo = 0, hi = boundaries.size() - 1;
    size_t best = 0;
    while (lo <= hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const std::string candidate = text.substr(0, boundaries[mid]) + ell;
        if (ui.measure_raw_uncached(candidate, size, w) <= max_w) {
            best = mid;
            lo = mid + 1;
        } else {
            if (mid == 0) break;
            hi = mid - 1;
        }
    }
    return text.substr(0, boundaries[best]) + ell;
}

int fit_text(Ui &ui, const std::string &s, int x, int y, int size, int min_size, int max_w, Color c, Weight w,
             Align a) {
    if (max_w <= 0 || s.empty()) return 0;
    if (ui.measure(s, size, w) <= max_w) return ui.text(s, x, y, size, c, w, a);
    if (ui.measure(s, min_size, w) > max_w) {
        std::string cut = ellipsize(ui, s, min_size, w, max_w);
        return ui.text(cut, x, y, min_size, c, w, a);
    }
    int lo = min_size, hi = size;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (ui.measure(s, mid, w) <= max_w) lo = mid;
        else hi = mid - 1;
    }
    return ui.text(s, x, y, lo, c, w, a);
}

int fit_text_raw(Ui &ui, const std::string &s, int x, int y, int size, int min_size, int max_w, Color c,
                 Weight w, Align a) {
    if (max_w <= 0 || s.empty()) return 0;
    if (ui.measure_raw(s, size, w) <= max_w) return ui.text_raw(s, x, y, size, c, w, a);
    if (ui.measure_raw(s, min_size, w) > max_w) {
        const std::string cut = ellipsize(ui, s, min_size, w, max_w);
        return ui.text_raw(cut, x, y, min_size, c, w, a);
    }
    int lo = min_size, hi = size;
    while (lo < hi) {
        const int mid = (lo + hi + 1) / 2;
        if (ui.measure_raw(s, mid, w) <= max_w) lo = mid;
        else hi = mid - 1;
    }
    return ui.text_raw(s, x, y, lo, c, w, a);
}

int vcenter(Ui &ui, int y, int h, int size, Weight w) {
    return y + (h - ui.line_height(size, w)) / 2;
}

int draw_wrapped(Ui &ui, const std::string &text, int x, int y, int size, int max_w, int line_gap, Color c,
                 Weight w, Align a, int max_lines) {
    if (text.empty() || max_lines <= 0 || max_w <= 0) return y;
    bool truncated = false;
    auto lines = application::wrap_text_lines(
        text, max_w, [&](const std::string &cand) { return ui.measure_raw_uncached(cand, size, w); }, max_lines,
        &truncated);
    if (truncated && !lines.empty()) lines.back() = ellipsize(ui, lines.back() + " \xE2\x80\xA6", size, w, max_w);
    const int lh = ui.line_height(size, w);
    int cy = y;
    for (const auto &line : lines) {
        ui.text_raw(line, x, cy, size, c, w, a);
        cy += lh + line_gap;
    }
    return cy;
}

namespace {
WrappedLineCache &wrap_cache() {
    static WrappedLineCache cache;
    return cache;
}

std::string wrap_key(Ui &ui, const std::string &text, int size, int max_w, Weight w) {
    std::string key;
    key.resize(17 + text.size());
    const uint64_t state = ui.render_state_key();
    const uint32_t sz = static_cast<uint32_t>(size);
    const uint32_t mw = static_cast<uint32_t>(max_w);
    memcpy(&key[0], &state, 8);
    memcpy(&key[8], &sz, 4);
    memcpy(&key[12], &mw, 4);
    key[16] = static_cast<char>(w);
    if (!text.empty()) memcpy(&key[17], text.data(), text.size());
    return key;
}
}  // namespace

WrappedLines wrap_lines(Ui &ui, const std::string &text, int size, int max_w, Weight w) {
    auto make_lines = [&]() {
        return std::make_shared<const std::vector<std::string>>(application::wrap_text_lines(
            text, max_w, [&](const std::string &cand) { return ui.measure_raw_uncached(cand, size, w); }));
    };
    if (text.size() > WrappedLineCache::kMaxInputTextBytes) return make_lines();
    std::string key = wrap_key(ui, text, size, max_w, w);
    auto &cache = wrap_cache();
    if (WrappedLines hit = cache.find(key)) return hit;
    WrappedLines lines = make_lines();
    if (WrappedLines stored = cache.insert(key, lines, text.size())) return stored;
    return lines;
}

int wrap_height(Ui &ui, const WrappedLines &lines, int size, int gap, Weight w) {
    return application::wrapped_text_height(static_cast<int>(lines ? lines->size() : 0), ui.line_height(size, w),
                                            gap);
}

int wrap_height(Ui &ui, const std::vector<std::string> &lines, int size, int gap, Weight w) {
    return application::wrapped_text_height(static_cast<int>(lines.size()), ui.line_height(size, w), gap);
}

void draw_text_lines(Ui &ui, const std::vector<std::string> &lines, int x, int y, int size, int gap, Color c,
                     Weight w, Align a) {
    const int lh = ui.line_height(size, w);
    int cy = y;
    for (const auto &line : lines) {
        ui.text_raw(line, x, cy, size, c, w, a);
        cy += lh + gap;
    }
}

void draw_text_lines(Ui &ui, const WrappedLines &lines, int x, int y, int size, int gap, Color c, Weight w,
                     Align a) {
    if (lines) draw_text_lines(ui, *lines, x, y, size, gap, c, w, a);
}

std::string plain_arrow(std::string s) {
    const std::string arrow = "\xE2\x86\x92";
    for (size_t p = 0; (p = s.find(arrow, p)) != std::string::npos;) {
        s.replace(p, arrow.size(), ">");
        p += 1;
    }
    return s;
}

void soft_shadow(Ui &ui, int x, int y, int w, int h, int strength) {
    ui.glow(x + w / 2, y + h / 2 + 8, w / 2 + 44, h / 2 + 44, alpha(kShade, strength));
}

void stage_bg(Ui &ui) {
    ui.release_cached_layer();
    ui.clear(kBase);
}

uint64_t visual_epoch() { return g_visual_epoch; }

void hash_mix(uint64_t &h, uint64_t v) {
    h ^= v;
    h *= 1099511628211ull;
}

void hash_text(uint64_t &h, const std::string &s) {
    for (unsigned char c : s) hash_mix(h, c);
    hash_mix(h, 0xff);
}

void hash_title_tile(uint64_t &h, const TitleTile &t) {
    hash_text(h, t.product_id);
    hash_text(h, t.name);
    hash_mix(h, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(t.art)));
    hash_mix(h, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(t.hero_art)));
    hash_mix(h, badge_hash_bits(t.badges));
    hash_mix(h, static_cast<uint64_t>(t.last_played_epoch));
    hash_mix(h, t.meta_loaded ? 1u : 0u);
    hash_mix(h, t.favorite ? 1u : 0u);
}

void hash_console_tile(uint64_t &h, const ConsoleTile &c) {
    hash_text(h, c.name);
    hash_text(h, c.type);
    hash_mix(h, static_cast<uint64_t>(static_cast<int>(c.status)));
}

void hash_shell_header(uint64_t &h, const Shell &sh) {
    hash_mix(h, sh.header_focused ? 1u : 0u);
    hash_mix(h, static_cast<uint64_t>(static_cast<int64_t>(sh.header_cursor)));
    hash_mix(h, sh.pad_present ? 1u : 0u);
    hash_mix(h, static_cast<uint64_t>(static_cast<int>(sh.overlay)));
    hash_text(h, sh.gamertag);
    hash_mix(h, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(sh.avatar)));
}

uint64_t backdrop_base_key(Ui &ui) {
    uint64_t h = 1469598103934665603ull;
    hash_mix(h, ui.render_state_key());
    hash_mix(h, visual_epoch());
    hash_text(h, i18n::language());
    hash_mix(h, static_cast<uint64_t>(ui.width()));
    hash_mix(h, static_cast<uint64_t>(ui.height()));
    return h;
}

void brand_mark(Ui &ui, int x, int y, int size) {
    // Compiled 256x256 OpenXCloud Arched Cloud X brand mark (monochrome white on all post-boot slots).
    ui.icon(Icon::Brand, x + size / 2, y + size / 2, size, kText);
}

// ---------------------------------------------------------------------------------------------
// Controller cues and footer dock
// ---------------------------------------------------------------------------------------------
bool ps_hint_glyph(const std::string &key, Glyph &glyph, Color &color) {
    if (!g_ps_hints) return false;
    if (key == "A") glyph = (g_layout_swaps & 1) ? Glyph::Circle : Glyph::Cross;
    else if (key == "B") glyph = (g_layout_swaps & 1) ? Glyph::Cross : Glyph::Circle;
    else if (key == "X") glyph = (g_layout_swaps & 2) ? Glyph::Triangle : Glyph::Square;
    else if (key == "Y") glyph = (g_layout_swaps & 2) ? Glyph::Square : Glyph::Triangle;
    else return false;
    color = glyph == Glyph::Cross    ? Color{96, 165, 250}
            : glyph == Glyph::Circle ? Color{248, 113, 113}
            : glyph == Glyph::Square ? Color{244, 114, 182}
                                     : Color{74, 222, 128};
    return true;
}

bool face_button_color(char c, Color &out) {
    if (c == 'A') out = kAccent;
    else if (c == 'B') out = Color{229, 80, 80};
    else if (c == 'X') out = Color{70, 160, 240};
    else if (c == 'Y') out = Color{240, 190, 60};
    else return false;
    return true;
}

std::string hint_key_label(const std::string &key) {
    if (g_ps_hints && (key == "LB / RB" || key == "LB/RB")) return "L1 / R1";
    return key;
}

int key_cap_width(Ui &ui, const std::string &key, int h = kHintKeyH) {
    Glyph g;
    Color gc;
    if (ps_hint_glyph(key, g, gc)) return h;
    Color fc;
    if (key.size() == 1 && face_button_color(key[0], fc)) return h;
    std::string shown = hint_key_label(key);
    return std::max(h, ui.measure(shown, kTypeKey, Weight::Bold) + scaled(20));
}

void draw_key_cap(Ui &ui, const std::string &key, int x, int y, int h = kHintKeyH) {
    Glyph g;
    Color gc;
    if (ps_hint_glyph(key, g, gc)) {
        ui.rounded(x, y, h, h, h / 3, kButton);
        ui.glyph(g, x + h / 2, y + h / 2, h * 62 / 100, gc);
        return;
    }
    Color fc;
    if (key.size() == 1 && face_button_color(key[0], fc)) {
        ui.rounded(x, y, h, h, h / 3, fc);
        ui.text(key, x + h / 2, vcenter(ui, y, h, kTypeKey, Weight::Bold), kTypeKey, Color{17, 18, 19},
                Weight::Bold, Align::Center);
        return;
    }
    std::string shown = hint_key_label(key);
    int w = std::max(h, ui.measure(shown, kTypeKey, Weight::Bold) + scaled(20));
    ui.rounded(x, y, w, h, scaled(8), kButton);
    fit_text(ui, shown, x + w / 2, vcenter(ui, y, h, kTypeKey, Weight::Bold), kTypeKey, scaled(11),
             w - scaled(12), kText, Weight::Bold, Align::Center);
}

int hint_width(Ui &ui, const Hint &h) {
    return key_cap_width(ui, h.key, kHintKeyH) + kHintKeyGap +
           ui.measure(T(h.label), kTypeHint, Weight::Regular);
}

void hint_draw(Ui &ui, const Hint &h, int x, int y) {
    int kw = key_cap_width(ui, h.key, kHintKeyH);
    draw_key_cap(ui, h.key, x, y, kHintKeyH);
    ui.text(T(h.label), x + kw + kHintKeyGap, vcenter(ui, y, kHintKeyH, kTypeHint, Weight::Regular), kTypeHint,
            kTextSoft, Weight::Regular);
}

void footer_hints(Ui &ui, const Hint *hints, int n, bool scrim) {
    if (n <= 0) return;
    const int W = ui.width(), H = ui.height();
    if (scrim)
        ui.gradient(0, H - kFooterScrimH, W, kFooterScrimH, alpha(kStage, 0), alpha(kStage, 205), false);
    const int y = H - kHintBottom - kHintKeyH;
    int x = W - kMargin;
    for (int i = n - 1; i >= 0; i--) {
        int w = hint_width(ui, hints[static_cast<size_t>(i)]);
        x -= w;
        hint_draw(ui, hints[static_cast<size_t>(i)], x, y);
        x -= kHintGap;
    }
}

void preview_watermark(Ui &ui) {
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
    const char *label_version = XC_PREVIEW_LABEL;
    if (!*label_version) label_version = app_version();
    const std::string label = std::string("PREVIEW ") + label_version;
    const int fs = kTypeBadge;
    const int pad_x = scaled(12);
    const int h = scaled(30);
    const int w = ui.measure_raw(label, fs, Weight::Bold) + 2 * pad_x;
    const int x = scaled(24);
    const int y = ui.height() - h - scaled(20);
    ui.rounded(x, y, w, h, kRadiusPill, Color{11, 17, 21, 205});
    ui.text_raw(label, x + pad_x, vcenter(ui, y, h, fs, Weight::Bold), fs, kTextSoft, Weight::Bold);
#else
    (void)ui;
#endif
}


// ---------------------------------------------------------------------------------------------
// Entitlement badges, cards, focus chips
// ---------------------------------------------------------------------------------------------
BadgeStyle primary_badge_style(const Badges &b) {
    if (!b.cloud_playable) return BadgeStyle::Unavailable;
    if (b.game_pass) return BadgeStyle::GamePass;
    if (b.ea_play) return BadgeStyle::EaPlay;
    if (b.ubisoft_plus) return BadgeStyle::UbisoftPlus;
    if (b.early_access) return BadgeStyle::Neutral;
    if (b.owned) return BadgeStyle::Neutral;
    if (b.free_to_play) return BadgeStyle::Neutral;
    return BadgeStyle::Cloud;
}

std::string badge_label(const Badges &b) {
    if (!b.cloud_playable) return T("Requires purchase");
    if (b.game_pass) return "GAME PASS";
    if (b.ea_play) return "EA PLAY";
    if (b.ubisoft_plus) return "UBISOFT+";
    if (b.early_access) return T("Early access");
    if (b.owned) return T("Owned");
    if (b.free_to_play) return T("Free to play");
    return "";
}

int draw_styled_badge(Ui &ui, BadgeStyle style, const std::string &label, int x, int y, int h,
                      int font_size, bool dark_tag) {
    if (label.empty() || h <= 0) return 0;
    // Exact xbox-tv-ui-port monochrome service badges:
    // - GAME PASS: crisp 42x26 monochrome white pill card with dark stacked "GAME" / "PASS"
    // - EA Play: 68x26 monochrome SDF emblem
    // - U+: 48x26 monochrome notched ribbon
    if (!dark_tag && style == BadgeStyle::GamePass) {
        const int cw = 42, ch = 26;
        ui.rounded(x, y, cw, ch, 3, kText);
        ui.text_raw("GAME", x + cw / 2, y + 1, 10, kTextOnLight, Weight::Bold, Align::Center);
        ui.text_raw("PASS", x + cw / 2, y + 12, 10, kTextOnLight, Weight::Bold, Align::Center);
        return cw;
    }
    if (!dark_tag && style == BadgeStyle::EaPlay) {
        ui.icon_rect(Icon::BadgeEAPlay, x, y, 68, 26, kText);
        return 68;
    }
    if (!dark_tag && style == BadgeStyle::UbisoftPlus) {
        ui.icon_rect(Icon::BadgeUbisoftPlus, x, y, 48, 26, kText);
        return 48;
    }
    if (dark_tag) {
        const int pad_x = scaled(10);
        const int w = std::max(h, ui.measure_raw(label, font_size, Weight::Bold) + 2 * pad_x);
        const Color bg = style == BadgeStyle::Unavailable ? alpha(kDanger, 68) : Color{255, 255, 255, 26};
        const Color fg = style == BadgeStyle::Unavailable ? kDangerText : kText;
        ui.rounded(x, y, w, h, kRadiusPill, bg);
        ui.text_raw(label, x + w / 2, vcenter(ui, y, h, font_size, Weight::Bold), font_size, fg, Weight::Bold,
                    Align::Center);
        return w;
    }
    const int fs = std::max(14, font_size);
    const int ty = vcenter(ui, y, h, fs, Weight::Bold);
    const Color fg = style == BadgeStyle::Unavailable ? kDangerText : Color{255, 255, 255, 238};
    ui.text_raw(label, x + 1, ty + 1, fs, Color{0, 0, 0, 170}, Weight::Bold, Align::Left);
    return ui.text_raw(label, x, ty, fs, fg, Weight::Bold, Align::Left);
}

int draw_tile_badge(Ui &ui, const Badges &b, int x, int y, int h, bool dark_tag, int max_w) {
    const std::string label = badge_label(b);
    if (label.empty() || h <= 0) return 0;
    const BadgeStyle style = primary_badge_style(b);
    if (dark_tag) {
        // Corner pill over arbitrary cover art: crisp contrast on both dark and bright artwork.
        if (style == BadgeStyle::GamePass) {
            const int cw = 42, ch = 26;
            if (max_w > 0 && cw > max_w) return 0;
            ui.rounded(x, y, cw, ch, 4, kText);
            ui.rounded_outline(x, y, cw, ch, 4, 1, Color{12, 14, 18, 160});
            ui.text_raw("GAME", x + cw / 2, y + 1, 10, kTextOnLight, Weight::Bold, Align::Center);
            ui.text_raw("PASS", x + cw / 2, y + 12, 10, kTextOnLight, Weight::Bold, Align::Center);
            return cw;
        }
        if (style == BadgeStyle::EaPlay || style == BadgeStyle::UbisoftPlus) {
            const int iw = (style == BadgeStyle::EaPlay) ? 68 : 48;
            const int pw = iw + 12;
            if (max_w > 0 && pw > max_w) return 0;
            const int ph = std::max(h, 28);
            ui.rounded(x, y, pw, ph, kRadiusPill, Color{12, 14, 18, 204});
            ui.rounded_outline(x, y, pw, ph, kRadiusPill, 1, Color{255, 255, 255, 42});
            ui.icon_rect(style == BadgeStyle::EaPlay ? Icon::BadgeEAPlay : Icon::BadgeUbisoftPlus,
                         x + 6, y + (ph - 26) / 2, iw, 26, kText);
            return pw;
        }
        const int fs = std::max(14, kTypeBadge);
        const int pad_x = 10;
        const int ph = std::max(h, 26);
        int w = std::max(ph, ui.measure_raw(label, fs, Weight::Bold) + 2 * pad_x);
        if (max_w > 0) w = std::min(w, max_w);
        if (w <= 0) return 0;
        const int inner_pad = std::min(pad_x, std::max(0, (w - 4) / 2));
        const int text_max_w = std::max(1, w - 2 * inner_pad);
        const Color bg = style == BadgeStyle::Unavailable ? Color{66, 20, 24, 224} : Color{12, 14, 18, 214};
        const Color fg = style == BadgeStyle::Unavailable ? kDangerText : kText;
        ui.rounded(x, y, w, ph, kRadiusPill, bg);
        ui.rounded_outline(x, y, w, ph, kRadiusPill, 1, Color{255, 255, 255, 42});
        fit_text_raw(ui, label, x + w / 2, vcenter(ui, y, ph, fs, Weight::Bold), fs, 11, text_max_w,
                     fg, Weight::Bold, Align::Center);
        return w;
    }
    return draw_styled_badge(ui, style, label, x, y, h, kTypeBadge, false);
}

void draw_favorite_badge(Ui &ui, int x, int y, int w) {
    const auto r = application::tile_favorite_badge_rect(x, y, w);
    ui.rounded(r.x, r.y, r.w, r.h, r.w / 2, Color{12, 14, 18, 204});
    ui.rounded_outline(r.x, r.y, r.w, r.h, r.w / 2, 1, Color{255, 255, 255, 42});
    ui.icon(Icon::Star, r.x + r.w / 2, r.y + r.h / 2, 16, kBrandLime);
}

const char *library_sort_pill_label(LibrarySort sort) {
    switch (clamp_library_sort(static_cast<int>(sort))) {
        case LibrarySort::Alphabetical: return T("Sort: A-Z");
        case LibrarySort::RecentlyAdded: return T("Sort: Recently added");
        case LibrarySort::FavoritesFirst: return T("Sort: Favorites first");
        case LibrarySort::OwnedFirst: return T("Sort: Owned first");
        case LibrarySort::Default:
        default: return T("Sort: Default");
    }
}

std::string format_relative_played_ui(int64_t played_epoch, int64_t now_epoch) {
    const auto rel = application::format_relative_played(played_epoch, now_epoch);
    switch (rel.kind) {
        case application::RelativePlayedKind::JustNow: return T("Just now");
        case application::RelativePlayedKind::MinutesAgo: return i18n::tr_count("{n}m ago", rel.value);
        case application::RelativePlayedKind::HoursAgo: return i18n::tr_count("{n}h ago", rel.value);
        case application::RelativePlayedKind::DaysAgo: return i18n::tr_count("{n}d ago", rel.value);
        case application::RelativePlayedKind::WeeksAgo: return i18n::tr_count("{n}w ago", rel.value);
        default: return {};
    }
}

std::string format_total_playtime_ui(int minutes) {
    if (minutes <= 0) return {};
    if (minutes < 60) return i18n::tr_count("{n}m played", minutes);
    const int h = minutes / 60;
    const int m = minutes % 60;
    if (m == 0) return i18n::tr_replace("{h}h played", "{h}", std::to_string(h));
    std::string out = i18n::tr_replace("{h}h {m}m played", "{h}", std::to_string(h));
    const std::string tok = "{m}";
    for (size_t pos = 0; (pos = out.find(tok, pos)) != std::string::npos;) {
        const std::string ms = std::to_string(m);
        out.replace(pos, tok.size(), ms);
        pos += ms.size();
    }
    return out;
}

std::string format_remaining_ui(int seconds) {
    const auto r = application::split_remaining_seconds(seconds);
    if (!r.valid) return {};
    if (r.less_than_minute) return T("< 1m left");
    if (r.hours <= 0) return i18n::tr_count("{n}m left", r.minutes);
    if (r.minutes == 0) return i18n::tr_replace("{h}h left", "{h}", std::to_string(r.hours));
    std::string out = i18n::tr_replace("{h}h {m}m left", "{h}", std::to_string(r.hours));
    const std::string tok = "{m}";
    for (size_t pos = 0; (pos = out.find(tok, pos)) != std::string::npos;) {
        const std::string ms = std::to_string(r.minutes);
        out.replace(pos, tok.size(), ms);
        pos += ms.size();
    }
    return out;
}

const char *recency_bucket_label(int64_t played_epoch, int64_t now_epoch) {
    switch (application::classify_recency_bucket(played_epoch, now_epoch)) {
        case application::RecencyBucket::Today: return T("Today");
        case application::RecencyBucket::Yesterday: return T("Yesterday");
        case application::RecencyBucket::PastWeek: return T("Past week");
        case application::RecencyBucket::PastMonth: return T("Past month");
        case application::RecencyBucket::Older: return T("Older");
        default: return "";
    }
}

int fit_optional(Ui &ui, const std::string &primary, const char *fallback, int x, int y, int size, int min_size,
                 int max_w, Color c, Weight w, Align a) {
    if (!primary.empty()) return fit_text(ui, primary, x, y, size, min_size, max_w, c, w, a);
    return fit_text(ui, std::string(T(fallback)), x, y, size, min_size, max_w, c, w, a);
}

int play_chip(Ui &ui, int x, int y, int h) {
    const int fs = kTypeSmall;
    const char *label = T("Play");
    const int tw = ui.measure(label, fs, Weight::Bold);
    const int icon = scaled(13);
    const int pad = scaled(14);
    const int gap = scaled(6);
    const int w = pad + icon + gap + tw + pad;
    ui.rounded(x, y, w, h, h / 2, kAccent);
    ui.icon(Icon::Play, x + pad + icon / 2, y + h / 2, icon, kAccentInk);
    ui.text(label, x + pad + icon + gap, vcenter(ui, y, h, fs, Weight::Bold), fs, kAccentInk, Weight::Bold);
    return w;
}

void art_rounded(Ui &ui, SDL_Texture *tex, int x, int y, int w, int h, int r, Color mask_bg, Icon fallback,
                 MotionState *motion, double t) {
    if (w <= 0 || h <= 0) return;
    const bool fluid = motion && motion->is_fluid(t);
    const float alpha_01 =
        (tex && fluid) ? motion->art_fades.sample(reinterpret_cast<uintptr_t>(tex), t, motion->tier) : 1.0f;
    ds::cover_image(ui, tex, x, y, w, h, r, alpha_01, t, fluid, mask_bg, fallback);
}

// ---------------------------------------------------------------------------------------------
// Static hooks
// ---------------------------------------------------------------------------------------------
void set_logo(SDL_Texture *logo) {
    if (g_logo != logo) ++g_visual_epoch;
    g_logo = logo;
}
void set_logo_mask(SDL_Texture *logo_mask) {
    if (g_logo_mask != logo_mask) ++g_visual_epoch;
    g_logo_mask = logo_mask;
}
void set_controller_hints(bool playstation, int layout_swaps) {
    const int swaps = layout_swaps & 3;
    if (g_ps_hints != playstation || g_layout_swaps != swaps) ++g_visual_epoch;
    g_ps_hints = playstation;
    g_layout_swaps = swaps;
}

std::string signin_qr_url(const std::string &uri, const std::string &code) {
    if (code.empty()) return uri;
    return uri + (uri.find('?') == std::string::npos ? "?otc=" : "&otc=") + code;
}

}  // namespace xs::screens
