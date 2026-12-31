pragma Singleton
import QtQuick
import Ravel.Shell

QtObject {
    id: m

    // ---- RAV-53 motion modes (Q1) ----
    // config.toml motion.mode: "system" (default: follow the desktop), "full", "reduced", or "off"
    // (file only). RavelConfig resolves "system" from the desktop's reduce-animations setting
    // (portal / kdeglobals) and updates effectiveMotionMode live.
    // "full": everything. "reduced": fades and colour changes only (<= 150 ms), no movement, scale
    // or springs. "off": everything instant.
    readonly property string mode: RavelConfig.effectiveMotionMode    // "full" | "reduced" | "off"
    readonly property bool reducedMotion: mode !== "full"             // unchanged meaning: no movement
    readonly property bool fadesAllowed: mode !== "off"
    // Set only by the motion tests and recorder. Animators (the press springs) write the item's
    // property back only when they finish, so a trace can't see them move; with this set, the
    // components that use Animators run the same move (same duration, same curve) on a NumberAnimation
    // twin that updates the item every frame. The product never sets it.
    property bool traceAnimators: false
    readonly property real scale: reducedMotion ? 0.0 : 1.0

    // Movement: full speed under Full, instant otherwise (unchanged behaviour).
    function ms(baseDuration: real): int {
        return Math.round(baseDuration * scale)
    }
    // Fades: full under Full, capped at 150 ms under Reduced, instant under Off.
    function fade(d: real): int {
        return mode === "full" ? Math.round(d) : (mode === "reduced" ? Math.min(Math.round(d), 150) : 0)
    }

    // Standard duration tokens (§5.1)
    readonly property int fast: ms(90)
    readonly property int quick: ms(140)
    readonly property int base: ms(200)
    readonly property int slow: ms(260)

    // Ardia-grounded micro-interaction & transition tokens (RAV-32)
    readonly property int fullscreenMs: ms(220)
    readonly property int hoverInMs: ms(50)
    readonly property int hoverOutMs: ms(200)
    readonly property int hoverGlideMs: ms(95)
    readonly property int folderDisplacementMs: ms(150)
    readonly property real pressScaleControl: 0.97
    readonly property real pressScaleIcon: 0.92

    // Interaction-specific durations (§5.2)
    readonly property int hoverIn: hoverInMs
    readonly property int hoverOut: hoverOutMs
    readonly property int pressDown: ms(70)
    readonly property int pressUp: ms(120)
    // RAV-53 item 3 (Q2): docked hide and show are both sidebarDock (160 ms on slideCurve).
    readonly property int sidebarCollapse: sidebarDock
    readonly property int sidebarExpand: sidebarDock
    readonly property int loadingSimulate: ms(3000)
    readonly property int loadingFinish: ms(120)
    readonly property int loadingFade: ms(240)

    // Interaction dwell / dismiss timers (not motion-scaled, §1.5, RAV-29, RAV-40)
    readonly property int peekOpenDelay: 55
    readonly property int peekCloseDelay: 250
    readonly property int consentDwell: 500
    readonly property int sharingBreath: 1800
    readonly property int sharingFade: fade(300)
    readonly property int dwellDelay: 220
    // RAV-263: how long a dragged tab rests on another tab's middle before letting go makes a split.
    // Until then the middle looks like a move and drops as one. Shorter than dwellDelay so a split
    // comes quickly, long enough that a short rest on the way to a drop doesn't make one by accident.
    readonly property int splitDwellDelay: 180
    readonly property int folderExpandDwellDelay: 450
    readonly property int pillRevealCollapseDelay: 120
    readonly property int tabHoverOpenDelay: 420
    readonly property int tabHoverGraceDelay: 180
    readonly property int tabHoverBridgeMaxDelay: 450
    readonly property int tabHoverWarmWindow: 320

    // RAV-40 pop-out cards & URL pill reveal durations (motion-scaled)
    readonly property int popoutIn: ms(180)
    readonly property int popoutOut: ms(120)
    readonly property int pillRevealStagger: ms(28)
    readonly property int pillRevealOut: ms(120)
    readonly property int tileConfirm: ms(160)
    readonly property int tabHoverGlide: hoverGlideMs

    // RAV-43 folder Tile Grid durations
    readonly property int folderGridMorph: ms(200)            // List <-> Grid height morph (= base)
    readonly property int folderTileStagger: ms(14)           // per-tile entrance delay
    readonly property int folderTileStaggerMax: ms(84)        // cap (7th tile onward lands together)
    readonly property int tabHoverTileRetargetDelay: 110      // NOT scaled: dwell timer, like tabHoverOpenDelay
    readonly property int zoomIndicatorHold: 1500             // NOT scaled: zoom pill auto-hide dwell (RAV-116)

    // RAV-51 Settings
    readonly property int settingsPageIn: quick          // 140
    readonly property int settingsHistorySlide: base     // 200
    readonly property real settingsHistoryShift: 16      // px, back/forward
    readonly property real settingsSubpageShift: 24      // px, sub-page push/pop
    readonly property int settingsJumpScroll: slow       // 260
    readonly property int settingsHitIn: quick           // 140
    readonly property int settingsHitHold: 700           // NOT scaled
    readonly property int settingsHitReducedHold: 1500   // NOT scaled: reduced-motion static hold
    readonly property int settingsHitOut: ms(800)

    // Easing curves (§5.1, Ardia EmilEaseOut)
    readonly property var emilEaseOut: [0.22, 1.0, 0.36, 1.0, 1.0, 1.0]
    readonly property var easeOutCurve: emilEaseOut
    readonly property var easeInOutCurve: [0.4, 0.0, 0.2, 1.0, 1.0, 1.0]
    readonly property var easeInCurve: [0.55, 0.0, 1.0, 0.45, 1.0, 1.0]
    // popCurve follows Bounce (RAV-53 §4.1): Subtle keeps today's [0.34, 1.56, 0.64, 1].
    readonly property var popCurve: _bounce.iconPop
    readonly property var springCurve: [0.3, 1.35, 0.55, 1.0, 1.0, 1.0]   // peak ≈ 1.04 (4% overshoot)

    // Icon micro-motion (RAV-34)
    readonly property int iconHoverMove:   ms(120)   // nudges/rotations on hover-in
    readonly property int iconHoverReturn: ms(200)
    readonly property int iconImpulseOut:  ms(70)
    readonly property int iconImpulseBack: ms(260)
    readonly property int iconSpin:        ms(560)
    readonly property int iconSettleMax:   ms(480)
    readonly property int iconLoopPeriod:  1200      // NOT scaled: loops are gated by reducedMotion, never 0 ms
    readonly property int iconMorph:       ms(220)
    readonly property int iconFadeOut:     ms(120)
    readonly property int iconFadeIn:      ms(160)
    readonly property int iconPop:         ms(280)
    readonly property int folderOpen:      ms(260)
    readonly property int folderClose:     ms(180)
    readonly property int themeMorphIn:    ms(300)
    readonly property int themeMorphOut:   ms(140)
    readonly property int copyReveal:      ms(200)
    readonly property real iconHoverNudgePx:   1
    readonly property real iconPressNudgePx:   2
    readonly property real iconImpulseNudgePx: 3
    readonly property real gearHoverDeg: 30
    readonly property real gearClickDeg: 60      // = hex symmetry period, lands pixel-identical

    // ---- RAV-53 curves (Easing.BezierSpline) ----
    readonly property var snappyCurve: [0.2, 0.9, 0.25, 1.0, 1.0, 1.0]    // list moves, travel, reveal scroll (Cra .snappy)
    readonly property var slideCurve:  [0.25, 1.0, 0.5, 1.0, 1.0, 1.0]    // docked sidebar (Wren EASE_SLIDE)
    readonly property var hideCurve:   [0.14, 0.0, 0.53, 1.0, 1.0, 1.0]   // hover sidebar leaving (Arc)
    readonly property var drawerCurve: [0.32, 0.72, 0.0, 1.0, 1.0, 1.0]   // drawers, Peek growth (Wren EASE_DRAWER)
    readonly property var leaveCurve:  [0.0, 0.0, 0.58, 1.0, 1.0, 1.0]    // fades that must be seen going (Wren EASE_LEAVE)
    readonly property var outCubicCurve: [0.215, 0.61, 0.355, 1.0, 1.0, 1.0]

    // ---- RAV-53 spring shapes, as exact multi-segment BezierSpline curves ----
    // Generated by docs/design/rav-53/tools/spring-bezier.mjs (error <= 0.4 % of travel), so springs
    // run on Animators (render thread) instead of QML's GUI-thread SpringAnimation. A spring's
    // normalized shape depends only on its damping ratio; its response only sets the duration. So
    // six shapes cover every spring below, and each spring token is a (duration, shape) pair.
    readonly property var criticalCurve: [0.012,0,0.0239,0.0151,0.0359,0.0379,0.0602,0.0842,0.0845,0.1603,0.1088,0.236,0.1419,0.339,0.1751,0.4421,0.2082,0.5269,0.2487,0.6309,0.2893,0.7099,0.3299,0.7686,0.3771,0.8368,0.4242,0.879,0.4714,0.9083,0.5246,0.9414,0.5779,0.9585,0.6311,0.9699,0.6899,0.9826,0.7488,0.9881,0.8076,0.9917,0.8718,0.9956,0.9359,1,1,1]   // zeta 1.0: no overshoot
    readonly property var zeta080Curve: [0.012,0,0.0239,0.015,0.0359,0.0387,0.0602,0.0869,0.0845,0.1695,0.1088,0.255,0.1419,0.3715,0.1751,0.4929,0.2082,0.5922,0.2487,0.7137,0.2893,0.8042,0.3299,0.8657,0.3771,0.9373,0.4242,0.9724,0.4714,0.9916,0.5246,1.0133,0.5779,1.0156,0.6311,1.0151,0.6899,1.0146,0.7488,1.0102,0.8076,1.0073,0.8718,1.0041,0.9359,1,1,1]    // 1.5 % past
    readonly property var zeta072Curve: [0.012,0,0.0239,0.0178,0.0359,0.0458,0.0602,0.1029,0.0845,0.2008,0.1088,0.3003,0.1419,0.4361,0.1751,0.5742,0.2082,0.6816,0.2487,0.8131,0.2893,0.9013,0.3299,0.9542,0.3771,1.0156,0.4242,1.0332,0.4714,1.0374,0.5246,1.0422,0.5779,1.031,0.6311,1.0226,0.6899,1.0134,0.7488,1.0062,0.8076,1.0027,0.8718,0.9989,0.9359,1,1,1]    // 3.8 % past
    readonly property var zeta070Curve: [0.012,0,0.0239,0.0186,0.0359,0.0481,0.0602,0.1079,0.0845,0.2105,0.1088,0.3143,0.1419,0.4558,0.1751,0.5986,0.2082,0.7078,0.2487,0.8415,0.2893,0.9279,0.3299,0.9773,0.3771,1.0347,0.4242,1.0462,0.4714,1.046,0.5246,1.0457,0.5779,1.0312,0.6311,1.0214,0.6899,1.0105,0.7488,1.0036,0.8076,1.0006,0.8718,0.9974,0.9359,1,1,1]    // 4.6 % past
    readonly property var zeta055Curve: [0.012,0,0.0239,0.0289,0.0359,0.0741,0.0602,0.166,0.0845,0.3219,0.1088,0.4688,0.1419,0.6691,0.1751,0.8489,0.2082,0.9585,0.2487,1.0928,0.2893,1.1302,0.3299,1.126,0.3771,1.1211,0.4242,1.0705,0.4714,1.0386,0.5246,1.0026,0.5779,0.9864,0.6311,0.9843,0.6899,0.9821,0.7488,0.9915,0.8076,0.9962,0.8718,1.0013,0.9359,1,1,1]    // 12.6 % past
    readonly property var zeta045Curve: [0.012,0,0.0239,0.0425,0.0359,0.1079,0.0602,0.2407,0.0845,0.462,0.1088,0.6502,0.1419,0.9068,0.1751,1.0932,0.2082,1.1635,0.2487,1.2496,0.2893,1.1862,0.3299,1.1195,0.3771,1.042,0.4242,0.9751,0.4714,0.9617,0.5246,0.9467,0.5779,0.9766,0.6311,0.992,0.6899,1.0091,0.7488,1.0102,0.8076,1.0065,0.8718,1.0025,0.9359,1,1,1]    // 20.5 % past

    // Springs that never bounce, at every Bounce level:
    readonly property int springPress:  ms(162)   // response 0.12 s, zeta 1.0, on criticalCurve (Ardia PRESS)
    readonly property int springPager:  ms(277)   // response 0.205 s, zeta 1.0, on criticalCurve (Arc's pager)

    // ---- RAV-53 Bounce (Q4: adjustable, §4.1) ----
    // config.toml motion.bounce: "none" | "subtle" (default) | "playful". Every token below is a
    // binding, so a change takes effect on the next animation that starts, with no restart.
    // Reduced/Off ignore it: ms() is 0 there, so no spring ever runs.
    readonly property string bounce: RavelConfig.motionBounce
    // The springs' physical parameters (response s, damping ratio) for each level; the curve checks
    // in the motion tests compare the BezierSpline shapes against these.
    readonly property var bounceSets: ({
        none:    { release: 297, releaseCurve: criticalCurve, releaseSpring: [0.22, 1.0],
                   pop: 378, popShape: criticalCurve, popSpring: [0.28, 1.0],
                   reveal: 243, revealCurve: criticalCurve, revealSpring: [0.18, 1.0],
                   iconPop: [0.22, 1.0, 0.36, 1.0, 1.0, 1.0], jumpScale: 1.03, revealMarginPx: 0 },
        subtle:  { release: 518, releaseCurve: zeta055Curve, releaseSpring: [0.28, 0.55],
                   pop: 477, popShape: zeta070Curve, popSpring: [0.32, 0.70],
                   reveal: 268, revealCurve: zeta080Curve, revealSpring: [0.20, 0.80],
                   iconPop: [0.34, 1.56, 0.64, 1.0, 1.0, 1.0], jumpScale: 1.04, revealMarginPx: 8 },
        playful: { release: 716, releaseCurve: zeta045Curve, releaseSpring: [0.32, 0.45],
                   pop: 666, popShape: zeta055Curve, popSpring: [0.36, 0.55],
                   reveal: 320, revealCurve: zeta072Curve, revealSpring: [0.22, 0.72],
                   iconPop: [0.34, 1.75, 0.64, 1.0, 1.0, 1.0], jumpScale: 1.07, revealMarginPx: 14 }
    })
    readonly property var _bounce: bounceSets[bounce] || bounceSets.subtle
    readonly property int springRelease: ms(_bounce.release)          // release after a press
    readonly property var springReleaseCurve: _bounce.releaseCurve
    readonly property int springPop: ms(_bounce.pop)                  // toasts, Peek buttons, frost dot, wake
    readonly property var springPopCurve: _bounce.popShape
    readonly property int springReveal: ms(_bounce.reveal)            // hover sidebar reveal
    readonly property var springRevealCurve: _bounce.revealCurve
    readonly property real jumpScale: _bounce.jumpScale               // repeated toast
    // Extra glass behind the reveal's swing (§4.1). Defined and checked, but not drawn: Ravel's hover
    // card is inset 6 px, so the swing moves it away from the window edge and never shows the desktop.
    readonly property int revealMarginPx: _bounce.revealMarginPx
    readonly property bool bounceOvershoots: bounce !== "none"        // None: jumps are two plain tweens

    // ---- RAV-53 durations ----
    readonly property int pillGlide: ms(165)        // active tab pill (Ardia GLIDE_MS)
    // RAV-53 item 1: when the active item moves to or from something that isn't a row in the same
    // list (an Essential, a folder tile, a split row), the pill fades out at the source and in at
    // the target instead of flying across. Reduced and Off: it appears and goes at once (item 1:
    // "jumps; no fade"), so this is a movement-class duration, not fade().
    readonly property int pillFade: ms(120)
    readonly property int listMove: ms(220)         // rows displaced, folder children, travel (Cra 0.22)
    readonly property int travel: listMove
    readonly property int gapSlide: ms(125)         // drag gap and insertion nudge (Dia via Cra)
    readonly property real gapNudgePx: 3
    readonly property int rowGrow: ms(180)          // Wren ROW_IN height
    readonly property int rowFadeIn: fade(140)
    readonly property int rowFadeDelay: ms(50)
    readonly property int rowFadeOut: fade(120)
    readonly property int rowFold: ms(200)          // Wren ROW_OUT height
    readonly property int rowFoldDelay: ms(60)
    readonly property int staggerStep: folderTileStagger      // 14
    readonly property int staggerMax: folderTileStaggerMax    // 84
    // RAV-53 batch 2 (items 5, 6, 8, 12, 14): the parts of the spec that weren't tokens yet.
    readonly property int folderChildIn: ms(160)    // item 5: a folder's children drop in (y and opacity, emil)
    readonly property real folderChildDropPx: 6     // ... from 6 px above
    readonly property int folderChildOut: ms(90)    // item 5: they fade out on easeIn while rising
    readonly property real folderChildRisePx: 4
    readonly property real rowSlideOutPx: 8         // item 6: a closed row slides 8 px left as it fades
    readonly property real travelLift: 0.015        // item 8: the travelling tab's lift, peaking halfway
    readonly property int travelTitleFade: ms(80)   // item 8: row <-> tile, the title fades in the first/last 80 ms
    readonly property int insertLineGlide: ms(90)   // item 12: the insertion line glides (emil)
    readonly property int dragLift: ms(120)         // item 12: lifting a row scales the drag ghost ...
    readonly property real dragLiftScale: 1.02      // ... to 1.02, with its shadow
    readonly property real pressScaleRow: 0.985
    readonly property int sidebarDock: ms(160)      // replaces sidebarCollapse 220 / sidebarExpand 260
    readonly property int sidebarHide: ms(110)      // hover sidebar leaving
    readonly property int pagerFeatherPx: 16        // Space pager: soft viewport edge while moving (item 4)
    readonly property int pagerSliverHidePx: 24     // a page with less than this inside the viewport is hidden
    readonly property int pagerSliverFullPx: 80     // ... and fully shown from this much
    readonly property int selectionGlide: ms(120)   // palette and list highlights
    readonly property int menuGlide: ms(90)
    readonly property int scopeDip: ms(120)
    readonly property real scopeDipScale: 0.97
    readonly property int loadHandoff: ms(180)
    readonly property int peekGrow: ms(205)

    // RAV-192: a page moving into Mini Ravel and back. Each window only moves its own content (Mini
    // Ravel can't be placed relative to the main window). Under Reduced both only fade.
    readonly property int miniRavelIn: popoutIn                     // emilEaseOut
    readonly property int miniRavelFadeIn: fade(180)
    readonly property int miniRavelOut: popoutOut                   // leaveCurve
    readonly property int miniRavelFadeOut: fade(120)
    readonly property real miniRavelScale: 0.96
    readonly property int pageSettle: peekGrow                      // drawerCurve
    readonly property int pageSettleFade: fade(205)
    readonly property real pageHeldScale: 0.42                      // RAV-309: a page carried over the others
    readonly property int splitHandleIn: fade(90)                  // RAV-264: the bar above a page
    readonly property int splitHandleOut: fade(200)
    readonly property real pageSettleScale: 0.985
    readonly property real pageSettleOpacity: 0.6                   // never from 0: no blank pane
    readonly property int pageFrameWait: 80                         // longest wait for the page's first frame at its new size

    // RAV-491: Picture-in-Picture enter & return-to-tab transitions (zero black flash on reparent/resize).
    readonly property int pipEnter: ms(180)
    readonly property int pipEnterFade: fade(180)
    readonly property int pipExit: ms(130)
    readonly property int pipExitFade: fade(130)
    readonly property real pipScale: 0.94
    readonly property int pipEnterFrameWait: 160                    // NOT scaled: bounded wait for PiP-sized frame + placement
    readonly property int pipReturnFrameWait: 180                   // NOT scaled: bounded wait for restored full-tab frame
    readonly property int pipReturnFade: fade(120)                  // smooth cross-fade off the return cover once frame is ready

    // RAV-62 sidebar media player: the funnel, the stack and the strip's media dot (design §6).
    readonly property int mediaFunnelMouth: quick              // emilEaseOut grow, easeInOutCurve close
    readonly property int mediaFunnelNeckDelay: rowFadeDelay
    readonly property int mediaFunnelNeck: peekGrow            // drawerCurve
    readonly property int mediaFunnelRetract: rowFold          // hideCurve
    readonly property int mediaFunnelMouthClose: quick
    readonly property int mediaFunnelMouthCloseDelay: ms(120)
    // How long a pause must last before the funnel retracts. Not scaled, like the dwell timers;
    // MediaController::kPauseHoldMs holds the same 300 ms for the dot, the chip and the funnel.
    readonly property int mediaFunnelPauseHold: 300
    readonly property int mediaFunnelReach: quick
    readonly property int mediaFunnelGlide: tabHoverGlide
    readonly property int mediaFunnelFade: fade(150)           // reduced motion: the funnel only fades
    readonly property int mediaSwitch: ms(160)                 // emilEaseOut
    readonly property int mediaSwitchFade: fade(160)            // the swap's fade legs: a plain cross-fade under Reduced
    readonly property int mediaSleepDim: fade(240)
    readonly property int mediaDotTint: fade(240)
    readonly property int reducedFade: 120          // what reduced mode uses instead of a movement

    // RAV-53 item 13: toasts. Arrive on springPop (y +8 -> 0, scale 0.96 -> 1), opacity 100 ms emil;
    // leave 120 ms leaveCurve to 0.98. Reduced: fade only.
    readonly property real toastRiseY: 8
    readonly property real toastFromScale: 0.96
    readonly property real toastLeaveScale: 0.98
    readonly property int toastFadeIn: fade(100)
    readonly property int toastLeave: fade(120)
    readonly property int toastJumpTween: ms(90)    // Bounce None: 1.03 up and back as two 90 ms emil tweens

    // RAV-53 item 3: the hover sidebar's reveal under Reduced is a 120 ms fade.
    readonly property int sidebarRevealFade: fade(120)

    // ---- RAV-48 sleep levels (§2.0) ----
    // Fades and colour changes only, so they use fade(): kept (capped at 150 ms) under Reduced.
    readonly property int meterIn: fade(140)    // = quick
    readonly property int meterDelay: ms(40)    // after the card starts its 180 ms entrance
    readonly property int meterSwap: fade(90)   // = fast, number/state cross-fade
    readonly property int chipSelect: fade(140) // chip fill change

    // ---- RAV-86 glass popup & highlight motion (§3.5) ----
    readonly property int glassIn: quick
    readonly property int glassOut: fast
    readonly property int glassFadeIn: fade(reducedMotion ? reducedFade : 140)
    readonly property int glassFadeOut: fade(90)
    readonly property real glassFromScale: 0.96
    readonly property real glassLeaveScale: 0.98
    readonly property var glassInCurve: emilEaseOut
    readonly property var glassOutCurve: easeInCurve
    readonly property int glassHighlightGlide: ms(122)
    readonly property int glassHighlightFadeIn: fade(50)
    readonly property int glassHighlightFadeOut: fade(200)

    // ---- RAV-76 context menu grow & highlight spring ----
    readonly property int menuIn: base                                        // 200 ms open grow
    readonly property int menuOut: ms(120)                                    // 120 ms quicker reverse close
    readonly property int menuFadeIn: fade(reducedMotion ? reducedFade : 200) // 200 ms Full, 120 ms Reduced, 0 Off
    readonly property int menuFadeOut: fade(120)                              // 120 ms Full/Reduced, 0 Off
    readonly property real menuFromScale: 0.88
    readonly property real menuLeaveScale: 0.88
    readonly property var menuInCurve: criticalCurve                          // critically damped spring (zero overshoot)
    readonly property var menuOutCurve: easeInCurve
    readonly property real menuSubmenuSlidePx: 4.0
    readonly property real glassHighlightSpringResponse: 0.09                 // 90 ms critically damped spring
}
