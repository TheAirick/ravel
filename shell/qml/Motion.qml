pragma Singleton
import QtQuick
import Ravel.Shell

QtObject {
    id: m

    readonly property bool reducedMotion: RavelConfig.motionMode !== "full"
    readonly property real scale: reducedMotion ? 0.0 : 1.0

    function ms(baseDuration: real): int {
        return Math.round(baseDuration * scale)
    }

    // Standard duration tokens (§5.1)
    readonly property int fast: ms(90)
    readonly property int quick: ms(140)
    readonly property int base: ms(200)
    readonly property int slow: ms(260)
    readonly property int space: ms(300)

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
    readonly property int sidebarCollapse: ms(220)
    readonly property int sidebarExpand: ms(260)
    readonly property int peekIn: ms(200)
    readonly property int peekOut: ms(160)
    readonly property int loadingSimulate: ms(3000)
    readonly property int loadingFinish: ms(120)
    readonly property int loadingFade: ms(240)

    // Interaction dwell / dismiss timers (not motion-scaled, §1.5, RAV-29, RAV-40)
    readonly property int peekOpenDelay: 55
    readonly property int peekCloseDelay: 250
    readonly property int dwellDelay: 220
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

    // RAV-51 Settings
    readonly property int settingsPageIn: quick          // 140
    readonly property int settingsHistorySlide: base     // 200
    readonly property real settingsHistoryShift: 16      // px, back/forward
    readonly property real settingsSubpageShift: 24      // px, sub-page push/pop
    readonly property int settingsJumpScroll: slow       // 260
    readonly property int settingsHitIn: quick           // 140
    readonly property int settingsHitHold: 700           // NOT scaled
    readonly property int settingsHitOut: ms(800)
    readonly property int settingsGlyphTint: quick       // selected rail glyph colour cross-fade (Q1)

    // Easing curves (§5.1, Ardia EmilEaseOut)
    readonly property var emilEaseOut: [0.22, 1.0, 0.36, 1.0, 1.0, 1.0]
    readonly property var easeOutCurve: emilEaseOut
    readonly property var easeInOutCurve: [0.4, 0.0, 0.2, 1.0, 1.0, 1.0]
    readonly property var easeInCurve: [0.55, 0.0, 1.0, 0.45, 1.0, 1.0]
    readonly property var popCurve: [0.34, 1.56, 0.64, 1.0, 1.0, 1.0]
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

    // ---- RAV-48 sleep levels (§2.0) ----
    readonly property int meterIn: ms(140)      // = quick
    readonly property int meterDelay: ms(40)    // after the card starts its 180 ms entrance
    readonly property int meterSwap: ms(90)     // = fast, number/state cross-fade
    readonly property int chipSelect: ms(140)   // chip fill change
}
