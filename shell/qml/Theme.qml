pragma Singleton
import QtQuick
import Ravel.Shell

QtObject {
    id: t

    // ---- config inputs ----
    readonly property string density: RavelConfig.density
    readonly property bool dark: RavelConfig.darkMode
    readonly property bool glassOn: RavelConfig.glassAvailable
    readonly property int d: density === "compact" ? 0 : (density === "comfortable" ? 2 : 1)

    function pick(compactVal: real, defaultVal: real, comfortableVal: real): real {
        return d === 0 ? compactVal : (d === 2 ? comfortableVal : defaultVal)
    }

    // ---- ink & alpha helpers (§2.12–2.13) ----
    readonly property color ink: dark ? "#FFFFFF" : "#000000"
    function inkA(a: real): color { return Qt.rgba(ink.r, ink.g, ink.b, a) }
    function withA(c: color, a: real): color { return Qt.rgba(c.r, c.g, c.b, a) }
    // `top` as it looks painted over the solid color `below`.
    function over(top: color, below: color): color {
        return Qt.rgba(top.r * top.a + below.r * (1 - top.a), top.g * top.a + below.g * (1 - top.a),
            top.b * top.a + below.b * (1 - top.a), 1)
    }
    function luminance(c: color): real {
        var linear = v => v <= 0.04045 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4)
        return 0.2126 * linear(c.r) + 0.7152 * linear(c.g) + 0.0722 * linear(c.b)
    }
    // `tone` for words on the solid color `below`: as it is if it stands out by 4.5 to 1, else moved
    // toward the ink until it does (RAV-247).
    function readable(tone: color, below: color): color {
        var ground = luminance(below), words = tone
        for (var step = 0; step <= 20; ++step) {
            words = over(withA(ink, step / 20), tone)
            var l = luminance(words)
            if ((Math.max(l, ground) + 0.05) / (Math.min(l, ground) + 0.05) >= 4.6)
                break
        }
        return words
    }

    // ---- surface & color tokens (§2.12) ----
    readonly property color glass: withA(RavelConfig.glassColor, glassOn ? RavelConfig.glassOpacity : 1.0)
    readonly property color elevated: withA(RavelConfig.elevatedColor, dark ? 0.95 : 1.0)
    readonly property color popover: withA(RavelConfig.popoverColor, glassOn ? 0.94 : 1.0)
    readonly property color popoverStroke: inkA(0.12)
    readonly property color canvasRim: dark ? inkA(0.07) : inkA(0.08)
    readonly property color canvasBackdrop: dark ? "#111318" : "#FFFFFF"

    readonly property color fillHover: inkA(0.05)
    readonly property color fillRowHover: dark ? Qt.rgba(1, 1, 1, 0.088) : Qt.rgba(0, 0, 0, 0.065)
    readonly property color fillMuted: inkA(0.09)
    readonly property color fillUrlHover: inkA(0.12)
    readonly property color fillStrong: inkA(0.14)
    readonly property color fillButtonHover: inkA(0.08)
    readonly property color fillPressed: inkA(0.05)
    // Luminous translucent frosted glass fills for active tabs & split capsules (RAV-32)
    readonly property color tabActiveFill: dark ? Qt.rgba(1, 1, 1, 0.12) : Qt.rgba(1, 1, 1, 0.84)
    readonly property color tabActiveBorder: dark ? Qt.rgba(1, 1, 1, 0.22) : Qt.rgba(0, 0, 0, 0.12)
    readonly property color splitActiveCapsuleFill: dark ? Qt.rgba(1, 1, 1, 0.08) : Qt.rgba(1, 1, 1, 0.62)
    readonly property color splitActivePaneFill: dark ? Qt.rgba(1, 1, 1, 0.14) : Qt.rgba(1, 1, 1, 0.90)
    readonly property color stroke: inkA(0.13)
    readonly property color strokeHover: inkA(0.16)
    readonly property color strokeStrong: inkA(0.28)

    readonly property color textPrimary: dark ? inkA(0.92) : inkA(0.88)
    readonly property color textActive: dark ? inkA(0.95) : inkA(0.94)
    readonly property color textRow: dark ? inkA(0.86) : inkA(0.82)
    readonly property color textSecondary: dark ? inkA(0.62) : inkA(0.60)
    readonly property color textTertiary: inkA(0.42)
    readonly property color textDisabled: inkA(0.26)

    readonly property color iconPrimary: inkA(0.78)
    readonly property color iconSecondary: inkA(0.58)
    readonly property color iconMuted: inkA(0.45)
    readonly property color iconDisabled: inkA(0.26)
    readonly property color iconOnMedia: "#F5F7FA"
    readonly property color iconOnMediaMuted: Qt.rgba(0.96, 0.97, 0.98, 0.72)

    readonly property color accent: RavelConfig.accent
    readonly property color accentText: RavelConfig.accentText
    readonly property color danger: RavelConfig.danger
    readonly property color dangerHover: withA(danger, 0.85)
    readonly property color success: dark ? "#9ECE6A" : "#38701C"
    property color workspaceAccent: accent
    // True while fingers are tracking a live Space swipe so the glass tint blends 1:1 with swipe
    // progress; false on release/pick so it settles on Motion.springPager (RAV-76 / item 4).
    property bool workspaceAccentImmediate: false
    // Animated Space accent used by the sidebar glass tint and active pill so a Space switch
    // smoothly glides colour on Motion.springPager without re-evaluating hundreds of hidden or
    // per-row TabRow/Shape bindings on every frame of a 200-tab slide.
    property color workspaceAccentAnimated: workspaceAccent
    Behavior on workspaceAccentAnimated {
        enabled: !Theme.workspaceAccentImmediate && Motion.fadesAllowed
        ColorAnimation {
            duration: Motion.reducedMotion ? Motion.fade(Motion.reducedFade) : Motion.springPager
            easing.type: Easing.BezierSpline
            easing.bezierCurve: Motion.reducedMotion ? Motion.emilEaseOut : Motion.criticalCurve
        }
    }
    readonly property color workspaceTint: withA(workspaceAccentAnimated, glassOn ? RavelConfig.workspaceTintAlpha : (RavelConfig.workspaceTintAlpha * 0.75))
    readonly property color focusRing: withA(workspaceAccentAnimated, 0.65)
    readonly property color resizeGrip: inkA(0.25)

    // ---- RAV-182: the welcome's filled button ----
    readonly property color welcomeButton: dark ? "#F2F3F5" : "#24262C"
    readonly property color welcomeButtonHover: dark ? "#F4F4F6" : "#202127"
    readonly property color welcomeButtonText: dark ? "#16181D" : "#FFFFFF"

    // ---- RAV-42 background assistant activity tokens ----
    readonly property color agentAttention: dark ? "#F5B342" : "#C98A12"
    function agentTint(accentColor: color): color {
        return withA(Qt.tint(accentColor, "#3838BDF8"), 0.90)
    }

    // ---- native Settings page tokens (RAV-33 §2.4) ----
    readonly property color settingsPageBg: canvasBackdrop
    // RAV-51 §4.1/§4.2 card and row tokens.
    readonly property color settingsCardFill: dark ? inkA(0.045) : inkA(0.03)
    readonly property color settingsCardStroke: dark ? inkA(0.07) : inkA(0.08)
    readonly property color settingsRowDivider: inkA(0.07)
    readonly property color settingsRowHover: inkA(0.035)
    readonly property color settingsRowPress: inkA(0.06)
    readonly property color settingsControlFill: inkA(0.08)
    readonly property color settingsControlFillHover: inkA(0.11)
    readonly property color settingsControlRim: inkA(0.09)
    readonly property color settingsRailSelFill: inkA(0.10)            // RAV-51: neutral pill (was accent α0.16/0.12)
    readonly property color settingsRailHover: inkA(0.06)
    readonly property color settingsInfoFill: withA(workspaceAccent, 0.08)
    readonly property color settingsInfoStroke: withA(workspaceAccent, 0.25)
    readonly property color settingsWarningTone: "#E0AF68"
    // Words on an amber note's button: at least 4.5 to 1, also under the pointer (RAV-242).
    readonly property color settingsWarningText: dark ? "#EBC58D" : "#7A4B00"
    readonly property color settingsWarningFill: withA(settingsWarningTone, 0.10)
    readonly property color settingsWarningStroke: withA(settingsWarningTone, 0.35)
    readonly property color settingsDangerFill: withA(danger, 0.10)
    readonly property color settingsDangerStroke: withA(danger, 0.35)

    readonly property int settingsRailItemH: pick(30, 32, 36)
    readonly property int settingsPagePadX: pick(24, 28, 32)
    readonly property int settingsCardRadius: pick(10, 12, 14)
    // RAV-51: one minimum row height; rows with a description grow to fit (about 54 at default).
    readonly property int settingsRowMinH: pick(40, 44, 48)
    readonly property int settingsRowMinHSub: settingsRowMinH
    readonly property int settingsRowMinHPlain: settingsRowMinH
    readonly property int settingsRowPadX: pick(12, 14, 16)
    readonly property int settingsRowPadY: pick(8, 10, 12)
    readonly property int settingsRowGap: 12
    // RAV-62: child rows (Sidebar player's options under Mini Player) and the NEW tag after a title.
    readonly property int settingsRowIndent: pick(16, 18, 20)
    readonly property int settingsNewTagRadius: 4
    readonly property int settingsGroupGap: pick(16, 20, 24)
    readonly property int settingsGroupLabelGap: 6
    readonly property int settingsGroupLabelSize: 12
    // Dropdowns, segmented controls and secondary buttons share one height (RAV-51 §4.3).
    readonly property int settingsControlH: pick(24, 26, 28)
    readonly property int settingsControlRadius: 7
    readonly property int settingsSegH: settingsControlH
    readonly property int settingsToggleW: pick(34, 36, 38)
    readonly property int settingsToggleH: pick(20, 20, 22)
    readonly property int settingsSwatchSize: pick(20, 22, 24)
    readonly property int settingsDropdownH: settingsControlH

    // ---- RAV-51 Settings rail, header and search ----
    readonly property int settingsRailW: pick(200, 216, 232)
    readonly property int settingsRailIconW: 52
    readonly property int settingsRailPad: 12
    readonly property int settingsRailItemGap: 2
    readonly property int settingsRailGroupGap: 14
    readonly property int settingsRailHeadH: 22
    readonly property int settingsTile: pick(20, 22, 24)
    readonly property int settingsTileRadius: 6
    readonly property int settingsTileGlyphSize: pick(13, 14, 15)
    readonly property int settingsSearchH: 30
    readonly property int settingsHeaderH: 52
    readonly property int settingsTitleSize: pick(14, 15, 16)
    readonly property int settingsContentMaxW: 680
    readonly property color settingsTileFill: inkA(0.08)
    readonly property color settingsTileRim: inkA(0.07)
    readonly property color settingsTileGlyph: inkA(0.74)
    readonly property color settingsSearchFill: inkA(0.07)
    readonly property int settingsSearchValueMinW: 60
    readonly property real settingsSearchValueMaxRatio: 0.42
    readonly property color settingsEdge: inkA(0.08)
    readonly property color settingsHitFill: withA(workspaceAccent, 0.16)
    readonly property color settingsHitRim: withA(workspaceAccent, 0.50)
    readonly property color settingsMatchFill: withA(workspaceAccent, 0.26)
    // Erik's Q1 answer: every tile stays the neutral monochrome tile (option A); only the
    // selected page's glyph takes its category hue from option B. Light mode darkens the
    // hue so the glyph keeps contrast on the light tile.
    readonly property var settingsTileHues: ({
        "general": "#A0A8B8", "appearance": "#BB9AF7", "tabs": "#7AA2F7", "performance": "#9ECE6A",
        "passwords": "#E0AF68", "privacy": "#73DACA", "boosts": "#F7768E", "media": "#FF9E64", "fallback": "#7DCFFF",
        "shortcuts": "#A0A8B8", "automation": "#73DACA", "rules": "#E0AF68", "about": "#A0A8B8"
    })
    function settingsTileSelGlyph(slug: string): color {
        var hue = settingsTileHues[slug] || "#A0A8B8"
        return dark ? Qt.color(hue) : Qt.darker(hue, 1.45)
    }

    // ---- typography (§0.2 & §2.12) ----
    readonly property string fontFamily: RavelConfig.uiFontFamily
    readonly property int fontBody: pick(12, 13, 14)
    readonly property int fontSmall: pick(10, 11, 12)
    readonly property int fontWeightRegular: Font.Normal
    readonly property int fontWeightMedium: Font.Medium
    readonly property int fontWeightSemiBold: Font.DemiBold

    // ---- density geometry (§2.1 & §1.4) ----
    readonly property int sidebarPadX: pick(6, 8, 10)
    readonly property int sidebarPadTop: pick(6, 8, 10)
    readonly property int sidebarPadBottom: pick(6, 8, 10)
    readonly property int stackGap: pick(5, 6, 8)
    readonly property int utilityRowH: pick(28, 32, 36)
    readonly property int utilityBtn: pick(26, 28, 30)
    readonly property int utilityBtnGap: pick(6, 7, 8)
    readonly property int utilityRowInsetX: 2
    readonly property int urlPillH: pick(30, 34, 38)
    readonly property int urlPadX: 12
    readonly property int tileH: pick(34, 40, 46)
    readonly property int tileGap: pick(5, 6, 8)
    // ---- RAV-43 folder Tile Grid ----
    readonly property int folderTileH: pick(32, 36, 40)       // rowH + 2: one tile line ≈ one list row
    readonly property int folderPeekTileH: folderTileH - 4    // collapsed-folder peek strip (TabRow peek is rowH - 3)
    readonly property int folderTileRadius: pick(8, 9, 10)
    readonly property int folderTileMinW: 46                  // below this: 2 columns
    readonly property int folderGridPadY: 2                   // above the first and below the last tile line
    readonly property int folderTileCloseSize: 18             // hover close/unload micro button
    readonly property int folderTileCornerInset: 3
    readonly property int rowH: pick(30, 34, 38)
    readonly property int rowGap: pick(2, 3, 4)
    readonly property int dividerBlockH: pick(13, 17, 21)
    readonly property int bottomStripH: pick(26, 28, 32)
    readonly property int spaceDotDropSlop: pick(4, 5, 6)
    readonly property int organizerWidth: pick(232, 248, 264)
    readonly property int organizerMinCanvasWidth: 420
    readonly property int favicon: 16
    readonly property int radiusControl: pick(8, 10, 12)
    // RAV-62: the sidebar media card. Its corners and the funnel's fillets both bind to this one token.
    readonly property int radiusMediaCard: 12
    readonly property real mediaFunnelStem: 4
    readonly property real mediaFunnelNeck: 2.5        // the round tip's width
    readonly property real mediaFunnelRestGap: 7       // tip above the dot's top edge at rest
    readonly property real mediaFunnelTint: 0.28       // Space colour at the tip (hover); 0.20 at rest
    readonly property real mediaFunnelTintRest: 0.20
    readonly property real mediaFunnelRim: 0.40        // rim at the tip (hover); 0.30 at rest
    readonly property real mediaFunnelRimRest: 0.30
    readonly property int mediaFunnelLift: 6           // extra tray-to-strip gap while the front card is from another Space
    readonly property real mediaDotTint: dark ? 0.75 : 0.80
    readonly property int mediaDotLit: 8               // a pointed-at dot
    readonly property int mediaChipH: 18
    readonly property int mediaChipMaxW: 96
    readonly property int mediaChipDot: 6
    readonly property real mediaChipFill: 0.07
    readonly property int mediaChipCompactBelow: 240   // cards narrower than this show the dot-only chip
    readonly property int mediaRowH: 34
    readonly property int mediaRowArt: 22
    readonly property int mediaPeekH: 7
    readonly property int mediaPeekInsetStep: 8
    readonly property int mediaPeekRadiusStep: 2
    readonly property real mediaSleepDimOpacity: 0.55
    readonly property color mediaCardFill: dark ? Qt.rgba(1, 1, 1, 0.095) : Qt.rgba(0, 0, 0, 0.065)
    readonly property real pipBadgeFill: dark ? 0.16 : 0.14
    readonly property real pipBadgeRim: 0.36
    readonly property int radiusRow: pick(7, 8, 9)
    readonly property int radiusButton: 7
    readonly property int radiusClose: 5
    readonly property int rowPadL: pick(8, 9, 10)
    readonly property int iconTextGap: pick(6, 7, 8)
    readonly property int indentStep: pick(14, 16, 18)

    readonly property int closeBtnSize: 22
    readonly property int closeBtnInset: 5
    readonly property int windowControlSize: 24
    readonly property int windowControlGap: 4
    readonly property int windowControlGroupGap: 6

    readonly property int sidebarDefaultWidth: pick(280, 308, 336)
    readonly property int sidebarMinWidth: pick(220, 220, 240)
    readonly property int sidebarMaxWidth: 420
    readonly property int sidebarCollapseSnap: 180
    readonly property int resizeHandleWidth: 8
    readonly property int resizeGripWidth: 2
    readonly property int resizeGripHeight: 40
    readonly property int sidebarPeekHotZoneWidth: 18
    readonly property int peekEdgeWidth: sidebarPeekHotZoneWidth
    readonly property int windowResizeEdge: 6
    readonly property int windowResizeCorner: 12

    readonly property int canvasInset: RavelConfig.windowInset

    // ---- RAV-264 the handle in the frame above each page of a split ----
    readonly property int splitHandleMinFrame: 4    // a thinner frame has no room for it
    readonly property int splitHandleNear: 32       // the bar shows this close to a page's top
    readonly property int splitHandleCorner: 12     // not grabbed this close to a page's corners
    readonly property int splitHandleLowWidth: 120  // RAV-309: of the gap above a page that is under another
    readonly property int splitHandleResizeEdge: 2  // what is left of the frame for resizing a floating window
    readonly property int splitDragStart: 8         // for pages
    readonly property int splitDragFree: 36         // RAV-309: this far down a page leaves its row and goes anywhere
    readonly property int canvasRadius: RavelConfig.windowRadius

    // ---- RAV-40 pop-out cards nested inside the web canvas ----
    // Concentric corner radius math: an outer arc of radius R (canvasRadius) and an inner arc of
    // radius r, offset by gap g on both axes, are separated along the 45-degree diagonal by:
    //   d = sqrt(2) * (g + (r - R) * (1 - 1 / sqrt(2)))
    // When r = R - g, d = g (true concentric); r > R - g is slightly roomier; r < R - g pinches.
    // Clamping r = min(popoutRadiusMax, max(radiusControl, R - g)) keeps r within [8, 18] so very
    // round windows don't turn into pill cards (note: when R - g > 18, the upper clamp caps r at
    // 18 and does not guarantee d >= g).
    readonly property int popoutGap: sidebarPadX                    // 6 / 8 / 10: same rhythm as sidebar padding
    readonly property int popoutPad: pick(8, 10, 12)                // Site Controls inner padding
    readonly property int hoverCardPad: pick(6, 8, 10)              // Tab hover card inner padding
    readonly property int popoutRadiusMax: 18
    readonly property int popoutRadius: Math.min(popoutRadiusMax,
        Math.max(radiusControl, canvasRadius - popoutGap))
    readonly property int popoutTileRadius: Math.max(radiusRow, popoutRadius - popoutPad)
    readonly property int hoverTileRadius: Math.max(radiusRow, popoutRadius - hoverCardPad)
    readonly property int siteControlsW: pick(272, 288, 304)
    readonly property int tabHoverCardW: pick(244, 260, 276)
    readonly property int popoutTileH: tileH                        // 34 / 40 / 46: same height as Essentials tiles
    readonly property int hoverTileH: pick(40, 44, 48)
    readonly property int popoutRowH: pick(40, 44, 48)
    readonly property int popoutSectionGap: pick(10, 12, 14)
    readonly property color popoutTileFill: inkA(dark ? 0.065 : 0.045)
    readonly property color popoutTileFillHover: inkA(dark ? 0.105 : 0.08)
    readonly property color popoutTileStroke: inkA(dark ? 0.09 : 0.095)
    readonly property color popoutDivider: inkA(0.06)

    // ---- RAV-116 Zoom indicator pill ----
    readonly property int zoomIndicatorH: pick(34, 36, 38)
    readonly property int zoomIndicatorPadX: pick(6, 7, 8)
    readonly property int zoomIndicatorGap: 4
    readonly property int zoomIndicatorBtnSize: pick(24, 26, 28)
    readonly property int zoomIndicatorLevelMinW: 42
    readonly property int zoomIndicatorResetPadX: 8

    // ---- RAV-40 styled hover tooltips (global frosted pill) ----
    readonly property color tooltipBg: dark
        ? withA(Qt.darker(RavelConfig.popoverColor, 1.25), 0.96)
        : withA(RavelConfig.popoverColor, 0.98)
    readonly property color tooltipStroke: dark ? inkA(0.14) : inkA(0.12)
    readonly property color tooltipInnerRim: dark ? inkA(0.06) : Qt.rgba(1, 1, 1, 0.65)
    readonly property color tooltipKeyBg: dark ? inkA(0.10) : inkA(0.065)
    readonly property color tooltipKeyStroke: dark ? inkA(0.14) : inkA(0.11)
    readonly property int tooltipRadius: 8
    readonly property int tooltipPadX: 10
    readonly property int tooltipPadY: 6
    readonly property int tooltipFontSize: 12

    readonly property int fadeW: 24
    readonly property int loadingLineH: 2
    readonly property int loadingLineInset: 10
    readonly property int borderWidth: 1

    // ---- window defaults ----
    readonly property int windowDefaultWidth: 1280
    readonly property int windowDefaultHeight: 800
    readonly property int windowMinWidth: 720
    readonly property int windowMinHeight: 480

    // ---- legacy aliases (kept for compatibility until post-RAV-4 cleanup) ----
    readonly property color background: glass
    readonly property color surface: popover
    readonly property color surfaceElevated: elevated
    readonly property color surfaceHover: fillHover
    readonly property color border: stroke
    readonly property int spaceXs: 4
    readonly property int spaceSm: 8
    readonly property int spaceMd: 16
    readonly property int spaceLg: 24
    readonly property int spaceXl: 32
    readonly property int radiusSm: 6
    readonly property int radiusMd: 10
    readonly property int radiusLg: 14
    readonly property int fontSizeSm: fontSmall
    readonly property int fontSizeMd: fontBody
    readonly property int fontSizeLg: favicon
    readonly property int topBarHeight: 46
    readonly property int rowHeight: rowH

    // RAV-309: a sidebar row whose split has a page above another shows its map on two lines, each as high
    // as a half is in a row of one line.
    function splitRowH(oneLine: int, stacked: bool): int {
        return stacked ? 2 * oneLine - 3 : oneLine
    }
    readonly property int urlBarHeight: urlPillH
    readonly property int navButtonSize: utilityBtn
    readonly property int loadingBarHeight: loadingLineH

    // ---- RAV-48 sleep levels (docs/design/rav-48-sleep-levels.md §2.0) ----
    readonly property color sleepFrozenTone: Qt.rgba(0x7D / 255, 0xCF / 255, 0xFF / 255, 0.85)
    readonly property int   sleepGlyph: 10                       // meter glyph
    readonly property int   hoverMeterH: 14
    readonly property int   hoverMeterGap: 6                     // tiles → meter
    readonly property int   menuChipH: 22
    readonly property int   menuChipRadius: 6
    readonly property int   menuChipGap: 4
    readonly property int   menuChipPadX: 8
    readonly property color menuChipFill: inkA(0.06)
    readonly property color menuChipFillHover: inkA(0.10)
    readonly property color menuChipSelFill: withA(workspaceAccent, 0.18)
    readonly property color menuChipSelStroke: withA(workspaceAccent, 0.45)
    readonly property int   perfRowH: pick(36, 40, 44)
    readonly property int   perfStatH: pick(56, 64, 68)
    readonly property string fontMono: "monospace"

    // ---- RAV-86 unified glass tokens ----
    // Floating surfaces follow the sidebar's glass colour; an explicit popover colour in a user's
    // theme file still wins (Erik, Dec 18). Contrast guard is enabled from batch 3 onward.
    function compositeOver(fg: color, bg: color): color {
        var a = Math.max(0.0, Math.min(1.0, fg.a))
        var inv = 1.0 - a
        return Qt.rgba(fg.r * a + bg.r * inv, fg.g * a + bg.g * inv, fg.b * a + bg.b * inv, 1.0)
    }
    readonly property color glassTint: RavelConfig.hasCustomPopoverColor
        ? RavelConfig.popoverColor
        : RavelConfig.glassColor
    readonly property real glassTintAlpha: Math.min(0.86, Math.max(0.76, RavelConfig.glassOpacity + 0.02))
    readonly property color glassTintColor: withA(glassTint, glassTintAlpha)
    readonly property bool glassGuardEnabled: true
    readonly property real glassGuardAlpha: 0.92
    readonly property real glassGuardLo: 0.15
    readonly property real glassGuardHi: 0.70
    readonly property color glassSpaceTint: workspaceTint
    readonly property real glassBlurScale: 1.25
    readonly property color glassSolid: compositeOver(glassSpaceTint, withA(glassTint, 1.0))
    readonly property color glassRim: popoverStroke
    readonly property color glassDivider: popoutDivider
    readonly property color glassShadowColor: Qt.rgba(0, 0, 0, dark ? 0.44 : 0.24)

    // Media variant (always-dark over fullscreen video, e.g. FullscreenToast)
    readonly property color glassMediaTint: Qt.rgba(0.08, 0.09, 0.12, 0.78)
    readonly property color glassMediaSolid: Qt.rgba(0.08, 0.09, 0.12, 0.92)
    readonly property color glassMediaRim: Qt.rgba(1.0, 1.0, 1.0, 0.16)
    readonly property color glassMediaShadowColor: Qt.rgba(0, 0, 0, 0.45)

    // Shadow tiers: card matches hover pop-outs & RAV-83 start page (12/28/6);
    // panel matches large floating panels (18/40/12); tip matches tooltips/pills (7/14/3).
    readonly property var glassShadowCard: ({ sigma: 12.0, spread: 28.0, offsetY: 6.0 })
    readonly property var glassShadowPanel: ({ sigma: 18.0, spread: 40.0, offsetY: 12.0 })
    readonly property var glassShadowTip: ({ sigma: 7.0, spread: 14.0, offsetY: 3.0 })

    // Shape & density tiers
    readonly property int glassRadius: popoutRadius
    readonly property int glassRadiusPanel: glassRadius + 4
    readonly property int glassRadiusTip: tooltipRadius
    readonly property int glassPad: 4
    readonly property int glassPadPanel: 6
    readonly property int glassPadContent: popoutPad
    readonly property int glassRowRadius: Math.max(4, glassRadius - glassPad)
    readonly property int glassRowRadiusPanel: Math.max(6, glassRadiusPanel - glassPadPanel)
    readonly property int glassRowH: pick(26, 28, 30)
    readonly property int glassRowHTwoLine: popoutRowH

    // Row highlight states (§3.4)
    readonly property color glassHover: fillButtonHover
    readonly property color glassCurrent: inkA(0.12)
    readonly property color glassCurrentHover: fillStrong

    // Space colour header wash tokens (Erik, Dec 18)
    readonly property real spaceHeaderWashAlpha: dark ? 0.14 : 0.10
    readonly property real spaceHeaderWashFadeStop: 0.60
    readonly property color spaceHeaderBaseFill: dark ? inkA(0.02) : inkA(0.018)
}
