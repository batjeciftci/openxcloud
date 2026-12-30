// OpenXCloud 1:1 Xbox TV (XDS) design tokens: measured #060709 base surface, #17191B / #1B1D20
// / #1E2023 elevation ramp, rgba(64,69,77,0.55) glass buttons, #008746 primary Play CTA,
// #7CF25A OpenXCloud Signal Lime accents, and 4px #FFFFFF outer focus rings with soft 12px halo.
// All coordinates match the 1920x1080 reference 1:1 (scaled proportionally for 720p).
#pragma once

#include "ui.hpp"

namespace xs::ui::tok {

// Surface ramp (exact measured XDS dark #060709 base + elevation ramp).
constexpr Color kStage{6, 7, 9};                       // #060709 measured XDS base surface
constexpr Color kBase{6, 7, 9};                        // #060709
constexpr Color kBaseDeep{6, 7, 9};                    // #060709
constexpr Color kElevation1{23, 25, 27};               // #17191B (Settings rail / help card)
constexpr Color kElevation2{27, 29, 32};               // #1B1D20 (sheets / modals)
constexpr Color kElevation2Translucent{27, 29, 32, 250};  // #1B1D20FA
constexpr Color kSurface{30, 32, 35};                  // #1E2023 (tiles / cards)
constexpr Color kSurfaceRaised{37, 40, 44};            // #25282C
constexpr Color kSurfaceHigh{50, 54, 60};
constexpr Color kAvatarBackdrop{62, 67, 75};           // #3E434B
constexpr Color kDividerSubtle{72, 78, 88};            // #484E58
constexpr Color kSidebar{23, 25, 27};                  // #17191B Settings left rail
constexpr Color kCard{30, 32, 35};                     // #1E2023
constexpr Color kOverlay{27, 29, 32, 250};             // #1B1D20FA (Guide / Sheet / Modal)
constexpr Color kOverlayBar{30, 32, 35};               // #1E2023
constexpr Color kOverlayBorder{255, 255, 255, 42};     // crisp glass sheet border
constexpr Color kHairline{107, 117, 132, 51};          // #6B758433
constexpr Color kHairlineHighContrast{255, 255, 255, 110};
constexpr Color kSkeletonBase{255, 255, 255, 26};      // #FFFFFF1A
constexpr Color kSkeletonPeak{255, 255, 255, 58};
constexpr Color kShimmerBase{30, 32, 35};              // #1E2023 card backing under shimmer
constexpr Color kShimmerBand{255, 255, 255};
constexpr Color kShimmerStatic{36, 39, 44};
constexpr Color kField{21, 23, 25, 165};               // Search capsule fill
constexpr Color kHeaderActivePill{59, 63, 71, 77};     // rgba(59,63,71,0.30)
constexpr Color kTabActiveBg{255, 255, 255, 24};       // XDS active L2 tab pill
constexpr Color kPill{64, 69, 77, 140};                // rgba(64,69,77,0.55)
constexpr Color kPillHover{82, 88, 98, 178};
constexpr Color kRowHighlight{64, 69, 77, 140};
constexpr Color kGlassButton{64, 69, 77, 140};         // rgba(64,69,77,0.55)
constexpr Color kGlassButtonBorder{107, 117, 132, 51}; // #6B758433
constexpr Color kGlassBorderBright{255, 255, 255, 42};
constexpr Color kGlassButtonHover{82, 88, 98, 178};
constexpr Color kGlassButtonFocus{64, 69, 77, 140};
constexpr Color kButton{64, 69, 77, 140};
constexpr Color kButtonHover{82, 88, 98, 178};

// Ink scale.
constexpr Color kText{255, 255, 255};
constexpr Color kTextSoft{226, 229, 234};
constexpr Color kTextMuted{255, 255, 255, 166};        // rgba(255,255,255,0.65)
constexpr Color kTextMutedHighContrast{255, 255, 255, 215};
constexpr Color kTextDim{255, 255, 255, 115};          // rgba(255,255,255,0.45)
constexpr Color kTextOnLight{15, 17, 20};
constexpr Color kFocusRing{255, 255, 255};             // crisp 4px #FFFFFF + 12px soft white halo

// Ambient radial hero wash (Home default measured: rgba(86, 106, 87, 0.70)).
constexpr Color kHomeAmbientDefault{86, 106, 87, 178};
constexpr float kHomeAmbientCenterX = 0.4802f;
constexpr float kHomeAmbientCenterY = 0.0f;
constexpr float kHomeAmbientRadiusX = 0.44f;
constexpr float kHomeAmbientRadiusY = 0.6786f;

// Subscription badge accents.
constexpr Color kBadgeOffWhite{244, 247, 251};
constexpr Color kBadgeDarkBg{24, 29, 36};
constexpr Color kBadgeEaRed{255, 90, 95};
constexpr Color kBadgeUbisoftBlue{59, 130, 246};
constexpr Color kCardTagBg{16, 18, 22, 232};
constexpr Color kCardTagBorder{255, 255, 255, 41};

inline Color border_color(const Ui &ui) { return ui.high_contrast() ? kHairlineHighContrast : kHairline; }
inline Color muted_color(const Ui &ui) { return ui.high_contrast() ? kTextMutedHighContrast : kTextMuted; }
inline int focus_ring_width(const Ui &ui) { return ui.high_contrast() ? 5 : 4; }

// Brand & action accents.
constexpr Color kAccentCta{0, 135, 70};                // #008746 primary Play green
constexpr Color kAccentCtaRest{0, 135, 70};            // #008746
constexpr Color kAccentCtaHover{0, 119, 56};           // #007738 focused/hover Play green
constexpr Color kAccentCtaInk{255, 255, 255};          // #FFFFFF
constexpr Color kAccentBright{50, 164, 96};            // #32A460 online dot
constexpr Color kAccentHighlight{111, 220, 148};       // #6FDC94 highlight / active bar
constexpr Color kBrandLime{124, 242, 90};              // #7CF25A OpenXCloud Signal Lime
constexpr Color kAccent{0, 135, 70};                   // #008746 primary XDS green
constexpr Color kAccentInk{255, 255, 255};
constexpr Color kAccentGlow{0, 135, 70, 52};
constexpr Color kOnline{50, 164, 96};                  // #32A460

constexpr Color kDanger{229, 29, 35};                  // #E51D23
constexpr Color kDangerInk{255, 255, 255};
constexpr Color kDangerText{229, 29, 35};
constexpr Color kWarning{255, 185, 0};                 // #FFB900
constexpr Color kInfo{36, 154, 211};                   // #249AD3
constexpr Color kScrim{6, 7, 9, 186};
constexpr Color kScrimHeavy{6, 7, 9, 214};
constexpr Color kScrimLight{6, 7, 9, 148};
constexpr Color kShade{0, 0, 0, 255};

// Bounded GPU artwork cache limit (Smart-TV / webOS 4.10 GLES2 memory budget).
constexpr size_t kMaxActiveArtworkTextures = 22;

// Exact 1:1 1920x1080 reference scaling (SDL logical size scales cleanly to 1280x720).
constexpr int kUiScalePct = 100;
constexpr int scaled(int px) { return px; }
constexpr int scaled_even(int px) { return px + (px & 1); }

// Radii (exact XDS).
constexpr int kRadiusXs = 6;
constexpr int kRadiusSubTile = 8;
constexpr int kRadiusSm = 10;
constexpr int kRadiusMd = 12;
constexpr int kRadiusWide = 12;
constexpr int kRadiusIcon = 12;
constexpr int kRadiusCard = 16;
constexpr int kRadiusTile = 16;
constexpr int kRadiusPanel = 20;
constexpr int kRadiusSheet = 32;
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

// Exact 1080p typography ramp (text_scale 1 = 1.14x, 2 = 1.28x in Ui::text_px).
constexpr int kTypeDisplay = 96;   // Bold, Game Detail hero H1
constexpr int kTypeHero = 48;      // Bold, page title / Sign-in headline
constexpr int kTypePageTitle = 48; // Bold, Remote Play / Settings H1
constexpr int kTypeSection = 32;   // Bold, section headings & wide card titles
constexpr int kTypeHeading = 32;
constexpr int kTypeModal = 32;
constexpr int kTypeTitle = 26;     // Bold, square card titles, Play CTA, Guide rows, Library tabs
constexpr int kTypeBody = 26;      // Regular, relative last-played, filter pills, publisher
constexpr int kTypePanel = 26;
constexpr int kTypeSearch = 26;
constexpr int kTypeCard = 26;
constexpr int kTypeMeta = 20;      // Bold/Regular, Guide badge, body, rating, metadata
constexpr int kTypeValue = 20;
constexpr int kTypeSmall = 20;
constexpr int kTypeCaption = 18;   // Regular, captions & metadata
constexpr int kTypeHint = 18;
constexpr int kTypeBadge = 14;     // Compact entitlement micro-pill
constexpr int kTypeKey = 16;

// Shared shell: 80px outer margins (1760px content width), floating circular/pill header at y=32.
constexpr int kMargin = 80;
constexpr int kHomeMargin = kMargin;
constexpr int kHeaderY = 32;
constexpr int kHeaderHeight = 129;
constexpr int kHeaderBtnSize = 65;
constexpr int kHeaderCenterY = kHeaderY + kHeaderBtnSize / 2;
constexpr int kHeaderMargin = kMargin;
constexpr int kHeaderGradientH = 165;
constexpr int kHeaderGuideX = 80;
constexpr int kHeaderGuideW = 65;
constexpr int kHeaderGuideBadgeW = 123;
constexpr int kHeaderHomeX = 830;
constexpr int kHeaderLibraryX = 927;
constexpr int kHeaderSearchX = 1025;
constexpr int kHeaderConsolesX = 1620;
constexpr int kHeaderControllersX = 1693;
constexpr int kHeaderProfileX = 1767;
constexpr int kBrandMark = 42;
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

// Home grid: 5 square 280x280 cards + 6th collage tile (exact 80..1840) + wide 724x407 16:9 lower shelf.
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

// Remote Play consoles grid: exact 280x391 cards at y=292, gap=16.
constexpr int kConsolesColumns = 6;
constexpr int kConsolesGap = 16;
constexpr int kConsolesCardW = 280;
constexpr int kConsolesCardH = 391;
constexpr int kConsolesTop = 292;

// Shared page header.
constexpr int kPageTitleY = 172;
constexpr int kPageSubtitleY = kPageTitleY + 56;

// Library grid: 6-column 280x280 square grid; Search grid: 6-column 280x420 (2:3) portrait posters.
constexpr int kLibraryColumns = 6;
constexpr int kLibraryCardW = 280;
constexpr int kLibraryCardH = 280;
constexpr int kSearchPosterW = 280;
constexpr int kSearchPosterH = 420;
constexpr int kLibraryGapX = 16;
constexpr int kLibraryGapY = 16;
constexpr int kLibraryRowPitch = kLibraryCardH + kLibraryGapY;  // 296
constexpr int kLibraryTabsY = 140;
constexpr int kLibraryTabsH = 63;
constexpr int kLibrarySearchY = 129;
constexpr int kLibrarySearchH = 65;
constexpr int kLibrarySearchW = 960;
constexpr int kLibrarySearchX = 480;
constexpr int kSearchHeadingY = 224;
constexpr int kSearchGridY = 292;
constexpr int kLibraryFilterY = 259;
constexpr int kLibraryFilterH = 63;
constexpr int kLibrarySectionY = 355;
constexpr int kLibraryGridY = 403;
constexpr int kLibraryFooterSafe = 48;
constexpr int kKeyboardPad = 20;
constexpr int kKeyboardGap = 10;
constexpr int kKeyboardKeyH = 62;
constexpr int kLibraryKeyboardH = 320;
constexpr int kLibraryKeyboardGap = 16;

// Unified Guide drawer (Home & In-Stream): floating rounded 520x1048 (r=32) sheet.
constexpr int kGuideX = 16;
constexpr int kGuideY = 16;
constexpr int kGuideW = 520;
constexpr int kGuideH = 1048;
constexpr int kGuideRadius = 32;
constexpr int kGuidePad = 24;
constexpr int kGuideInnerW = kGuideW - 2 * kGuidePad;  // 472
constexpr int kGuideRailY = 24;
constexpr int kGuideTabW = 68;
constexpr int kGuideTabH = 60;
constexpr int kGuideTabBtn = 68;
constexpr int kGuideCloseBtn = 48;
constexpr int kGuideCardY = 124;
constexpr int kGuideCardH = 112;
constexpr int kGuideRowH = 76;
constexpr int kGuideRowGap = 12;
constexpr int kGuideBottomBarY = 972;
constexpr int kGuideUtilBtn = 64;
constexpr int kGuideMaskH = 280;

// Profile menu (right-anchored floating rounded sheet: 480x1048 r=32).
constexpr int kProfileW = 480;
constexpr int kProfileRight = 16;
constexpr int kProfileTop = 16;
constexpr int kProfilePad = 28;
constexpr int kProfileHeaderH = 356;
constexpr int kProfileRowH = 72;
constexpr int kProfileRowGap = 12;
constexpr int kProfileRowInset = 28;
constexpr int kProfileMaskH = 340;

// Settings full-screen two-pane sheet (456px #17191B left rail + 1464px right pane).
constexpr int kSettingsW = 1920;
constexpr int kSettingsH = 1080;
constexpr int kSettingsLeftW = 456;
constexpr int kSettingsPad = 44;
constexpr int kSettingsRowH = 88;
constexpr int kSettingRowGap = 16;

// Settings row grid: fixed shared columns for clean alignment across rows.
constexpr int kSettingsRowPadX = 28;
constexpr int kSettingsRowPadY = 14;
constexpr int kSettingsColGap = 16;
constexpr int kSettingsSmallGap = 12;
constexpr int kSettingsActionGap = 10;
constexpr int kSettingsValueW = 220;
constexpr int kSettingsSliderW = 196;
constexpr int kSettingsSliderH = 8;
constexpr int kSettingsSliderThumb = 20;
constexpr int kSettingsToggleW = 60;
constexpr int kSettingsToggleH = 34;
constexpr int kSettingsActionIcon = 22;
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
        c.control_x = lx1 - 120;
        c.control_w = 120;
        c.value_right = c.control_x - kSettingsActionGap;
        c.value_x = c.value_right - c.value_w;
    }
    const int label_right = (slider ? c.control_x : c.value_x) - kSettingsColGap;
    c.label_w = label_right > c.label_x ? label_right - c.label_x : 0;
    return c;
}

// Centered dialogs and transient overlays (780px r=32 XDS modal sheets).
constexpr int kDialogW = 780;
constexpr int kDialogPadX = 48;
constexpr int kDialogButtonW = 683;
constexpr int kDialogButtonH = 63;
constexpr int kDialogButtonGap = 16;
constexpr int kIdleW = 780;
constexpr int kIdleH = 148;

// Floating in-app toast: bottom-center capsule above safe margin.
constexpr int kToastMaxW = 760;
constexpr int kToastMinW = 420;
constexpr int kToastPadX = 24;
constexpr int kToastPadY = 16;
constexpr int kToastIcon = 28;
constexpr int kToastGap = 16;
constexpr int kToastLineGap = 4;
constexpr int kToastStackGap = 12;
constexpr int kToastBottomGap = 24;
constexpr int kToastPipGap = 20;

// Floating PiP dock: shared width/left so Settings can sit clear of it while a session plays.
constexpr int kPipMinW = 320;
constexpr int kPipBaseW = 420;
constexpr int pip_width(int screen_w) { return compute_pip_width(screen_w); }
constexpr int pip_left(int screen_w) { return screen_w - kMargin - pip_width(screen_w); }

inline Color alpha(Color c, int a) {
    c.a = static_cast<uint8_t>(a < 0 ? 0 : (a > 255 ? 255 : a));
    return c;
}

}  // namespace xs::ui::tok
