// OpenXCloud OLED dark design tokens: pitch-black #000000 stage/base ramp, elevated neutral
// surfaces for separation, Signal Lime accent limited to active/selected/Play, radii, spacing
// and type scale. All pixel metrics flow through one central UI scale (~1.15x).
#pragma once

#include "adapters/ui/sdl/ui.hpp"

namespace xs::ui::tok {

// Surface ramp (OLED dark): #000000 stage/base, elevated dark neutrals for cards and panels.
constexpr Color kStage{0, 0, 0};
constexpr Color kBase{0, 0, 0};
constexpr Color kBaseDeep{0, 0, 0};
constexpr Color kSurface{20, 22, 26};
constexpr Color kSurfaceRaised{28, 31, 36};
constexpr Color kSurfaceHigh{38, 42, 49};
constexpr Color kSidebar{12, 13, 15};
constexpr Color kCard{18, 20, 23};
constexpr Color kOverlay{22, 24, 28};
constexpr Color kOverlayBar{14, 16, 19};
constexpr Color kHairline{42, 49, 57};        // #2A3139 crisp 1px OLED border hairline
constexpr Color kHairlineHighContrast{78, 90, 104};  // #4E5A68 high-contrast border hairline
constexpr Color kShimmerBase{16, 19, 23};     // #101317 OLED skeleton tile base
constexpr Color kShimmerBand{26, 31, 38};     // #1A1F26 OLED skeleton shimmer sweep
constexpr Color kShimmerStatic{18, 21, 25};   // #121519 OLED static skeleton placeholder
constexpr Color kField{14, 15, 18};
constexpr Color kPill{50, 53, 59};
constexpr Color kPillHover{40, 43, 49};
constexpr Color kRowHighlight{52, 55, 61};
constexpr Color kButton{62, 67, 75};
constexpr Color kButtonHover{78, 80, 83};

// Ink scale.
constexpr Color kText{255, 255, 255};
constexpr Color kTextSoft{210, 213, 218};
constexpr Color kTextMuted{137, 145, 159};
constexpr Color kTextMutedHighContrast{194, 203, 214};  // #C2CBD6 high-contrast muted ink
constexpr Color kTextDim{107, 117, 132};

// Subscription badge accents (trademark-safe typographic pills with 3px left accent bars).
constexpr Color kBadgeOffWhite{244, 247, 251};     // #F4F7FB
constexpr Color kBadgeDarkBg{24, 29, 36};          // #181D24
constexpr Color kBadgeEaRed{255, 90, 95};          // #FF5A5F
constexpr Color kBadgeUbisoftBlue{59, 130, 246};   // #3B82F6

inline Color border_color(const Ui &ui) { return ui.high_contrast() ? kHairlineHighContrast : kHairline; }
inline Color muted_color(const Ui &ui) { return ui.high_contrast() ? kTextMutedHighContrast : kTextMuted; }

// OpenXCloud Signal Lime stays on Xbox's green-accent roles: Play/primary, On, Online.
constexpr Color kAccent{124, 242, 90};
constexpr Color kAccentInk{0, 0, 0};
constexpr Color kAccentGlow{124, 242, 90, 38};
constexpr Color kOnline{124, 242, 90};

constexpr Color kDanger{229, 29, 35};
constexpr Color kDangerInk{255, 255, 255};
constexpr Color kDangerText{255, 137, 155};
constexpr Color kWarning{255, 185, 0};
constexpr Color kInfo{36, 154, 211};
constexpr Color kScrim{0, 0, 0, 184};
constexpr Color kScrimHeavy{0, 0, 0, 224};
constexpr Color kScrimLight{0, 0, 0, 116};
constexpr Color kShade{0, 0, 0, 255};

// Central UI scale: every px token and screen literal derives from this one helper.
constexpr int kUiScalePct = 115;
constexpr int scaled(int px) { return (px * kUiScalePct + 50) / 100; }
constexpr int scaled_even(int px) {
    int v = scaled(px);
    return v + (v & 1);
}

// Radii: Xbox cards 10-14, panels 16-20, floating windows/sheets 20-24, pills full.
constexpr int kRadiusXs = scaled(6);
constexpr int kRadiusSm = scaled(10);
constexpr int kRadiusMd = scaled(12);
constexpr int kRadiusCard = scaled(14);
constexpr int kRadiusTile = scaled(16);
constexpr int kRadiusPanel = scaled(20);
constexpr int kRadiusSheet = scaled(24);
constexpr int kRadiusPill = 999;

// Spacing scale (4 px base).
constexpr int kSpace1 = scaled(4);
constexpr int kSpace2 = scaled(8);
constexpr int kSpace3 = scaled(12);
constexpr int kSpace4 = scaled(16);
constexpr int kSpace5 = scaled(20);
constexpr int kSpace6 = scaled(24);
constexpr int kSpace8 = scaled(32);
constexpr int kSpace10 = scaled(40);
constexpr int kSpace12 = scaled(48);
constexpr int kSpace14 = scaled(56);
constexpr int kSpace16 = scaled(64);

// Type scale (logical 1920x1080, matching the reference 24 px cap-height section heading).
constexpr int kTypeDisplay = scaled(56);
constexpr int kTypeHero = scaled(60);
constexpr int kTypeTitle = scaled(40);
constexpr int kTypeHeading = scaled(32);
constexpr int kTypeModal = scaled(30);
constexpr int kTypeSection = scaled(28);
constexpr int kTypePanel = scaled(26);
constexpr int kTypeSearch = scaled(25);
constexpr int kTypeCard = scaled(21);
constexpr int kTypeBody = scaled(21);
constexpr int kTypeValue = scaled(19);
constexpr int kTypeSmall = scaled(18);
constexpr int kTypeCaption = scaled(16);
constexpr int kTypeBadge = scaled(13);
constexpr int kTypeHint = scaled(18);
constexpr int kTypeKey = scaled(15);

// Shared shell: symmetric content margin, header navigation and footer hint dock.
constexpr int kMargin = scaled(64);
constexpr int kHomeMargin = kMargin;
constexpr int kHeaderCenterY = scaled(48);
constexpr int kHeaderMargin = kMargin;
constexpr int kHeaderGradientH = scaled(140);
constexpr int kBrandMark = scaled(34);
constexpr int kNavButton = scaled(52);
constexpr int kNavIcon = scaled(29);
constexpr int kNavSpacing = scaled(100);
constexpr int kAvatar = scaled(64);
constexpr int kHeaderController = scaled(52);
constexpr int kHeaderControllerIcon = scaled(32);
constexpr int kHintHeight = scaled(32);
constexpr int kHintBottom = scaled(24);
constexpr int kHintKeyH = scaled(32);
constexpr int kHintKeyText = scaled(15);
constexpr int kHintKeyGap = scaled(9);
constexpr int kHintGap = scaled(24);
constexpr int kFooterScrimH = kHintBottom + kHintKeyH + scaled(14);

// Shared grid: five columns on Home/Library, three wide cards on Consoles. Equal gutters on
// both axes and margins chosen so both grids fit 1920px exactly with symmetric outer edges.
constexpr int kGridGap = kSpace6;
constexpr int kHomeColumns = 5;
constexpr int kJumpGap = kGridGap;
constexpr int kJumpCardW = (1920 - 2 * kMargin - (kHomeColumns - 1) * kGridGap) / kHomeColumns;
constexpr int kJumpCardH = kJumpCardW;
constexpr int kHomeCardRadius = scaled(8);
constexpr int kJumpHeadingY = scaled(212);
constexpr int kJumpCardsY = kJumpHeadingY + scaled(52);
constexpr int kLowerHeadingY = kJumpCardsY + kJumpCardH + scaled(32);
constexpr int kLowerTilesY = kLowerHeadingY + scaled(48);
constexpr int kLowerTileH = scaled(277);
constexpr int kLowerFooterH = scaled(68);

constexpr int kConsolesColumns = 3;
constexpr int kConsolesGap = kGridGap;
constexpr int kConsolesCardW =
    (1920 - 2 * kMargin - (kConsolesColumns - 1) * kGridGap) / kConsolesColumns;
constexpr int kConsolesCardH = scaled(366);
constexpr int kConsolesTop = scaled(180);

// Shared page header (Library, Consoles, Controllers).
constexpr int kPageTitleY = scaled(88);
constexpr int kPageSubtitleY = kPageTitleY + scaled(48);

// Library grid: equal horizontal/vertical gutters, continuous vertical scroll. Rows are
// computed from the viewport height between the pinned search/filter header and the footer.
constexpr int kLibraryColumns = kHomeColumns;
constexpr int kLibraryCardW = kJumpCardW;
constexpr int kLibraryCardH = kJumpCardH;
constexpr int kLibraryGapX = kGridGap;
constexpr int kLibraryGapY = kGridGap;
constexpr int kLibraryRowPitch = kLibraryCardH + kLibraryGapY;
constexpr int kLibrarySearchY = kPageTitleY + scaled(52);
constexpr int kLibrarySearchH = scaled(56);
constexpr int kLibrarySearchW = scaled(980);
constexpr int kLibraryFilterY = kLibrarySearchY + kLibrarySearchH + scaled(13);
constexpr int kLibraryFilterH = scaled(44);
constexpr int kLibraryGridY = kLibraryFilterY + kLibraryFilterH + scaled(14);
constexpr int kLibraryFooterSafe = 80;   // reserved footer/hint area at the bottom
constexpr int kKeyboardPad = scaled(20);
constexpr int kKeyboardGap = scaled(8);
constexpr int kKeyboardKeyH = scaled(60);
constexpr int kLibraryKeyboardH = 4 * kKeyboardKeyH + 3 * kKeyboardGap + 2 * kKeyboardPad;
constexpr int kLibraryKeyboardGap = scaled(8);

// Floating Guide sidebar and stream menu share one inset, symmetric top/bottom and padding.
constexpr int kGuideInset = scaled(28);
constexpr int kGuideX = kGuideInset;
constexpr int kGuideY = kGuideInset;
constexpr int kGuideW = scaled_even(478);
constexpr int kGuideH = 1080 - 2 * kGuideInset;
constexpr int kGuidePad = scaled(16);
constexpr int kGuideMaskH = scaled(110);

// Profile menu (top-right floating panel; right edge shares the content margin).
constexpr int kProfileW = scaled_even(432);
constexpr int kProfileRight = kMargin;
constexpr int kProfileTop = scaled(112);
constexpr int kProfilePad = scaled(20);
constexpr int kProfileHeaderH = scaled(96);
constexpr int kProfileRowH = scaled(54);
constexpr int kProfileRowGap = scaled(2);
constexpr int kProfileRowInset = scaled(12);
constexpr int kProfileMaskH = kProfileHeaderH;

// Settings floating window (centered, even size for symmetric top/bottom/left/right margins).
constexpr int kSettingsW = scaled_even(1000);
constexpr int kSettingsH = scaled_even(696);
constexpr int kSettingsLeftW = scaled(284);
constexpr int kSettingsPad = scaled(28);
constexpr int kSettingsRowH = scaled(68);
constexpr int kSettingRowGap = scaled(2);

// Settings row grid: a fixed value column fits the longest localized readout and fixed control
// slots keep every slider track, toggle, action chevron and readout aligned across rows. Row
// label width derives from these columns, never from a measured value width.
constexpr int kSettingsRowPadX = scaled(20);
constexpr int kSettingsRowPadY = scaled(10);
constexpr int kSettingsColGap = scaled(16);
constexpr int kSettingsSmallGap = scaled(12);
constexpr int kSettingsActionGap = scaled(6);
constexpr int kSettingsValueW = scaled_even(208);  // 240px fits the longest localized value (~225px)
constexpr int kSettingsSliderW = scaled(140);
constexpr int kSettingsSliderH = scaled(6);
constexpr int kSettingsSliderThumb = scaled(18);
constexpr int kSettingsToggleW = scaled(48);
constexpr int kSettingsToggleH = scaled(28);
constexpr int kSettingsActionIcon = scaled(17);
constexpr int kSettingsLineGap = scaled(3);

struct SettingsRowColumns {
    int label_x = 0;
    int label_w = 0;
    int value_x = 0;
    int value_w = 0;
    int value_right = 0;
    int control_x = 0;
    int control_w = 0;
};

// Row content spans [lx0, lx1]. Sliders place the fixed track left of the fixed value column;
// toggles/actions put a fixed trailing control cell at the right edge and right-align their
// readout in the same fixed-width value column.
constexpr SettingsRowColumns settings_row_columns(int lx0, int lx1, bool toggle, bool slider) {
    SettingsRowColumns c;
    c.label_x = lx0;
    c.value_w = kSettingsValueW;
    if (slider) {
        c.value_right = lx1;
        c.value_x = c.value_right - c.value_w;
        c.control_x = c.value_x - kSettingsColGap - kSettingsSliderW;
        c.control_w = kSettingsSliderW;
    } else if (toggle) {
        c.control_x = lx1 - kSettingsToggleW;
        c.control_w = kSettingsToggleW;
        c.value_right = c.control_x - kSettingsSmallGap;
        c.value_x = c.value_right - c.value_w;
    } else {
        c.control_x = lx1 - kSettingsActionIcon;
        c.control_w = kSettingsActionIcon;
        c.value_right = c.control_x - kSettingsActionGap;
        c.value_x = c.value_right - c.value_w;
    }
    const int label_right = (slider ? c.control_x : c.value_x) - kSettingsColGap;
    c.label_w = label_right > c.label_x ? label_right - c.label_x : 0;
    return c;
}

// Centered dialogs and transient overlays.
constexpr int kDialogW = scaled_even(620);
constexpr int kDialogPadX = scaled(48);
constexpr int kDialogButtonW = scaled_even(230);
constexpr int kDialogButtonH = scaled_even(56);
constexpr int kDialogButtonGap = scaled_even(20);
constexpr int kIdleW = scaled_even(900);
constexpr int kIdleH = scaled_even(132);

// Floating in-app toast: bottom-center above footer hints, safe symmetric margins, raised card.
constexpr int kToastMaxW = scaled_even(900);
constexpr int kToastMinW = scaled(280);
constexpr int kToastPadX = scaled(20);
constexpr int kToastPadY = scaled(14);
constexpr int kToastIcon = scaled(24);
constexpr int kToastGap = scaled(14);
constexpr int kToastLineGap = scaled(3);
constexpr int kToastStackGap = scaled(10);
constexpr int kToastBottomGap = scaled(12);
constexpr int kToastPipGap = scaled(16);

// Floating PiP dock: shared width/left so Settings can sit clear of it while a session plays.
constexpr int kPipMinW = scaled(320);
constexpr int kPipBaseW = scaled(400);
constexpr int pip_width(int screen_w) {
    const int w = screen_w * kPipBaseW / 1920;
    return w < kPipMinW ? kPipMinW : w;
}
constexpr int pip_left(int screen_w) { return screen_w - kMargin - pip_width(screen_w); }

inline Color alpha(Color c, int a) {
    c.a = static_cast<uint8_t>(a < 0 ? 0 : (a > 255 ? 255 : a));
    return c;
}

}  // namespace xs::ui::tok
