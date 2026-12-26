// OpenXCloud 1:1 Xbox TV (XDS) OLED design tokens: pure #000000 stage, #1E2023 cards,
// #14161A sheets, rgba(64,69,77,0.55) glass buttons, #008746 primary Play CTA, #7CF25A brand
// lime accents, and 3px solid #FFFFFF outer focus rings. All coordinates match the 1920x1080
// reference 1:1 (scaled proportionally by SDL logical size for 720p).
#pragma once

#include "adapters/ui/sdl/ui.hpp"

namespace xs::ui::tok {

// Surface ramp (measured Xbox TV XDS dark + pure OLED #000000 stage).
constexpr Color kStage{0, 0, 0};
constexpr Color kBase{0, 0, 0};
constexpr Color kBaseDeep{0, 0, 0};
constexpr Color kSurface{30, 32, 35};                  // #1E2023
constexpr Color kSurfaceRaised{38, 41, 46};
constexpr Color kSurfaceHigh{50, 54, 60};
constexpr Color kSidebar{18, 20, 23};                    // #121417 Settings left rail
constexpr Color kCard{30, 32, 35};                     // #1E2023
constexpr Color kOverlay{20, 22, 26};                  // #14161A (Guide / Sheet / Modal)
constexpr Color kOverlayBar{28, 30, 35};
constexpr Color kOverlayBorder{255, 255, 255, 20};     // 1px border for Guide / Sheet / Modal
constexpr Color kHairline{255, 255, 255, 20};          // crisp 1px OLED border hairline
constexpr Color kHairlineHighContrast{255, 255, 255, 110};
constexpr Color kShimmerBase{22, 24, 28};
constexpr Color kShimmerBand{36, 40, 46};
constexpr Color kShimmerStatic{26, 28, 32};
constexpr Color kField{21, 23, 25, 140};               // rgba(21,23,25,0.55) Search/status pill
constexpr Color kTabActiveBg{255, 255, 255, 18};       // XDS subtle translucent active tab pill
constexpr Color kPill{64, 69, 77, 191};                // focused glass fill rgba(64,69,77,0.75)
constexpr Color kPillHover{82, 88, 98, 180};           // hover glass fill
constexpr Color kRowHighlight{64, 69, 77, 191};
constexpr Color kGlassButton{64, 69, 77, 140};         // rgba(64,69,77,0.55)
constexpr Color kGlassButtonBorder{107, 117, 132, 64}; // rgba(107,117,132,0.25)
constexpr Color kGlassButtonHover{82, 88, 98, 180};
constexpr Color kGlassButtonFocus{64, 69, 77, 191};
constexpr Color kButton{64, 69, 77, 140};
constexpr Color kButtonHover{82, 88, 98, 180};

// Ink scale.
constexpr Color kText{255, 255, 255};
constexpr Color kTextSoft{226, 229, 234};
constexpr Color kTextMuted{255, 255, 255, 166};        // rgba(255,255,255,0.65)
constexpr Color kTextMutedHighContrast{255, 255, 255, 215};
constexpr Color kTextDim{137, 145, 159};
constexpr Color kFocusRing{255, 255, 255};             // crisp 3px solid #FFFFFF (4px HC)

// Subscription badge accents (trademark-safe typographic pills with 3px left accent bars).
constexpr Color kBadgeOffWhite{244, 247, 251};     // #F4F7FB
constexpr Color kBadgeDarkBg{24, 29, 36};          // #181D24
constexpr Color kBadgeEaRed{255, 90, 95};          // #FF5A5F
constexpr Color kBadgeUbisoftBlue{59, 130, 246};   // #3B82F6
constexpr Color kCardTagBg{16, 18, 22, 232};       // Obsidian cover-art tag
constexpr Color kCardTagBorder{255, 255, 255, 41}; // rgba(255,255,255,0.16)

inline Color border_color(const Ui &ui) { return ui.high_contrast() ? kHairlineHighContrast : kHairline; }
inline Color muted_color(const Ui &ui) { return ui.high_contrast() ? kTextMutedHighContrast : kTextMuted; }
inline int focus_ring_width(const Ui &ui) { return ui.high_contrast() ? 4 : 3; }

// Brand & action accents.
constexpr Color kAccentCta{0, 135, 70};                // #008746 Xbox Play primary green
constexpr Color kAccentCtaRest{0, 119, 56};            // #007738 Xbox modal primary green
constexpr Color kAccentCtaHover{0, 158, 82};           // #009E52 focused/hover Play green
constexpr Color kAccentCtaInk{255, 255, 255};          // #FFFFFF
constexpr Color kBrandLime{124, 242, 90};              // #7CF25A OpenXCloud brand / live dot / progress
constexpr Color kAccent{124, 242, 90};                 // #7CF25A alias for brand/progress/online roles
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

// Exact 1:1 1920x1080 reference scaling (SDL logical size scales cleanly to 1280x720).
constexpr int kUiScalePct = 100;
constexpr int scaled(int px) { return px; }
constexpr int scaled_even(int px) { return px + (px & 1); }

// Radii (exact XDS).
constexpr int kRadiusXs = 6;
constexpr int kRadiusSm = 10;
constexpr int kRadiusMd = 12;
constexpr int kRadiusWide = 12;
constexpr int kRadiusIcon = 12;
constexpr int kRadiusCard = 16;
constexpr int kRadiusTile = 16;
constexpr int kRadiusPanel = 16;
constexpr int kRadiusSheet = 16;
constexpr int kRadiusDialog = 32;
constexpr int kRadiusPill = 9999;

// Spacing scale (4 px base).
constexpr int kSpace1 = 4;
constexpr int kSpace2 = 8;
constexpr int kSpace3 = 12;
constexpr int kSpace4 = 16;
constexpr int kSpace5 = 20;
constexpr int kSpace6 = 24;
constexpr int kSpace8 = 32;
constexpr int kSpace10 = 40;
constexpr int kSpace12 = 48;
constexpr int kSpace14 = 56;
constexpr int kSpace16 = 64;

// Exact 1080p typography ramp (text_scale == 1 applies 1.12x boost in Ui::text_px).
constexpr int kTypeDisplay = 96;   // Bold, Game Detail hero H1
constexpr int kTypeHero = 56;      // Bold, Home hero headline / Sign-in headline
constexpr int kTypeSection = 32;   // Bold, section headings & wide card titles
constexpr int kTypeHeading = 32;
constexpr int kTypeModal = 32;
constexpr int kTypeTitle = 26;     // Bold, square card titles, Play CTA, Guide rows, Library tabs
constexpr int kTypeBody = 26;      // Regular, relative last-played, filter pills, publisher
constexpr int kTypePanel = 26;
constexpr int kTypeSearch = 26;
constexpr int kTypeCard = 26;
constexpr int kTypeMeta = 20;      // Bold/Regular, PEGI rating, achievement stats, metadata
constexpr int kTypeValue = 20;
constexpr int kTypeSmall = 20;
constexpr int kTypeCaption = 18;   // Regular, captions & footer hints
constexpr int kTypeHint = 18;
constexpr int kTypeBadge = 14;     // Compact entitlement micro-pill on cards
constexpr int kTypeKey = 16;

// Shared shell: 80px outer margins (1760px content width), floating circular/pill header at y=32.
constexpr int kMargin = 80;
constexpr int kHomeMargin = kMargin;
constexpr int kHeaderY = 32;
constexpr int kHeaderBtnSize = 65;
constexpr int kHeaderCenterY = kHeaderY + kHeaderBtnSize / 2;  // 64
constexpr int kHeaderMargin = kMargin;
constexpr int kHeaderGradientH = 148;
constexpr int kHeaderGuideX = 80;
constexpr int kHeaderGuideW = 65;
constexpr int kHeaderHomeX = 830;
constexpr int kHeaderLibraryX = 927;
constexpr int kHeaderSearchX = 1025;
constexpr int kHeaderConsolesX = 1620;
constexpr int kHeaderControllersX = 1693;
constexpr int kHeaderProfileX = 1767;
constexpr int kBrandMark = 32;
constexpr int kNavButton = kHeaderBtnSize;
constexpr int kNavIcon = 32;
constexpr int kAvatar = kHeaderBtnSize;
constexpr int kHeaderController = kHeaderBtnSize;
constexpr int kHeaderControllerIcon = 32;
constexpr int kHintHeight = 32;
constexpr int kHintBottom = 24;
constexpr int kHintKeyH = 32;
constexpr int kHintKeyText = 16;
constexpr int kHintKeyGap = 10;
constexpr int kHintGap = 24;
constexpr int kFooterScrimH = kHintBottom + kHintKeyH + 20;

// Home grid: 6 square 280x280 cards (exact 80..1840) + wide 724x407 16:9 lower shelf.
constexpr int kGridGap = 16;
constexpr int kHomeColumns = 6;
constexpr int kJumpGap = 16;
constexpr int kJumpCardW = 280;
constexpr int kJumpCardH = 280;
constexpr int kHomeCardRadius = kRadiusCard;
constexpr int kJumpHeadingY = 432;
constexpr int kJumpCardsY = 496;
constexpr int kLowerHeadingY = 768;
constexpr int kLowerTilesY = 812;
constexpr int kLowerCardW = 724;
constexpr int kLowerCardH = 407;
constexpr int kLowerGap = 16;
constexpr int kLowerTileH = kLowerCardH;
constexpr int kLowerCardRadius = kRadiusWide;
constexpr int kLowerFooterH = 76;

// Remote Play consoles grid: exact play.xbox.com/en-us/remoteplay 280x391 cards at y=292, gap=16.
constexpr int kConsolesColumns = 6;
constexpr int kConsolesGap = 16;
constexpr int kConsolesCardW = 280;
constexpr int kConsolesCardH = 391;
constexpr int kConsolesTop = 292;

// Shared page header (Library, Consoles, Controllers).
constexpr int kPageTitleY = 128;
constexpr int kPageSubtitleY = kPageTitleY + 44;

// Library grid: exact 6-column 280x280 square grid under pill tabs (y=140) and filter pills (y=259).
constexpr int kLibraryColumns = 6;
constexpr int kLibraryCardW = 280;
constexpr int kLibraryCardH = 280;
constexpr int kLibraryGapX = 16;
constexpr int kLibraryGapY = 16;
constexpr int kLibraryRowPitch = kLibraryCardH + kLibraryGapY;  // 296
constexpr int kLibraryTabsY = 140;
constexpr int kLibraryTabsH = 63;
constexpr int kLibrarySearchY = 129;
constexpr int kLibrarySearchH = 65;
constexpr int kLibrarySearchW = 960;
constexpr int kLibrarySearchX = 480;
constexpr int kSearchHeadingY = 220;
constexpr int kSearchGridY = 292;
constexpr int kLibraryFilterY = 259;
constexpr int kLibraryFilterH = 63;
constexpr int kLibrarySectionY = 355;
constexpr int kLibraryGridY = 400;
constexpr int kLibraryFooterSafe = 80;
constexpr int kKeyboardPad = 16;
constexpr int kKeyboardGap = 8;
constexpr int kKeyboardKeyH = 54;
constexpr int kLibraryKeyboardH = 4 * kKeyboardKeyH + 3 * kKeyboardGap + 2 * kKeyboardPad;
constexpr int kLibraryKeyboardGap = 8;

// Unified Guide drawer (Home & In-Stream): floating rounded 520x1048 (r=32) OLED sheet.
constexpr int kGuideX = 16;
constexpr int kGuideY = 16;
constexpr int kGuideW = 520;
constexpr int kGuideH = 1048;
constexpr int kGuideRadius = 32;
constexpr int kGuidePad = 32;
constexpr int kGuideInnerW = kGuideW - 2 * kGuidePad;  // 456
constexpr int kGuideRailY = 16;
constexpr int kGuideTabBtn = 65;
constexpr int kGuideCloseBtn = 63;
constexpr int kGuideCardY = 105;
constexpr int kGuideCardH = 132;
constexpr int kGuideRowH = 64;
constexpr int kGuideRowGap = 16;
constexpr int kGuideBottomBarY = 952;
constexpr int kGuideUtilBtn = 63;
constexpr int kGuideMaskH = 260;

// Profile menu (top-right floating rounded sheet; exact play.xbox.com 480px r=32).
constexpr int kProfileW = 480;
constexpr int kProfileRight = 12;
constexpr int kProfileTop = 113;
constexpr int kProfilePad = 24;
constexpr int kProfileHeaderH = 136;
constexpr int kProfileRowH = 62;
constexpr int kProfileRowGap = 8;
constexpr int kProfileRowInset = 16;
constexpr int kProfileMaskH = kProfileHeaderH;

// Settings full-screen two-pane OLED sheet (exact play.xbox.com 456px left rail + right pane).
constexpr int kSettingsW = 1920;
constexpr int kSettingsH = 1080;
constexpr int kSettingsLeftW = 456;
constexpr int kSettingsPad = 40;
constexpr int kSettingsRowH = 74;
constexpr int kSettingRowGap = 8;

// Settings row grid: fixed shared columns for clean alignment across rows.
constexpr int kSettingsRowPadX = 20;
constexpr int kSettingsRowPadY = 12;
constexpr int kSettingsColGap = 16;
constexpr int kSettingsSmallGap = 12;
constexpr int kSettingsActionGap = 8;
constexpr int kSettingsValueW = 244;
constexpr int kSettingsSliderW = 160;
constexpr int kSettingsSliderH = 6;
constexpr int kSettingsSliderThumb = 18;
constexpr int kSettingsToggleW = 52;
constexpr int kSettingsToggleH = 30;
constexpr int kSettingsActionIcon = 18;
constexpr int kSettingsLineGap = 4;

struct SettingsRowColumns {
    int label_x = 0;
    int label_w = 0;
    int value_x = 0;
    int value_w = 0;
    int value_right = 0;
    int control_x = 0;
    int control_w = 0;
};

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
constexpr int kDialogW = 720;
constexpr int kDialogPadX = 48;
constexpr int kDialogButtonW = 280;
constexpr int kDialogButtonH = 64;
constexpr int kDialogButtonGap = 16;
constexpr int kIdleW = 960;
constexpr int kIdleH = 148;

// Floating in-app toast: bottom-center above footer hints.
constexpr int kToastMaxW = 960;
constexpr int kToastMinW = 320;
constexpr int kToastPadX = 24;
constexpr int kToastPadY = 16;
constexpr int kToastIcon = 24;
constexpr int kToastGap = 14;
constexpr int kToastLineGap = 4;
constexpr int kToastStackGap = 10;
constexpr int kToastBottomGap = 12;
constexpr int kToastPipGap = 16;

// Floating PiP dock: shared width/left so Settings can sit clear of it while a session plays.
constexpr int kPipMinW = 320;
constexpr int kPipBaseW = 420;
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