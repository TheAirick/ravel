pragma Singleton
import QtQuick
import Ravel.Shell

QtObject {
    id: m

    readonly property real scale: RavelConfig.motionMode === "off"
        ? 0.0
        : (RavelConfig.motionMode === "reduced" ? 0.5 : 1.0)

    function ms(baseDuration) {
        return Math.round(baseDuration * scale)
    }

    // Standard duration tokens (§5.1)
    readonly property int fast: ms(90)
    readonly property int quick: ms(140)
    readonly property int base: ms(200)
    readonly property int slow: ms(260)
    readonly property int space: ms(300)

    // Interaction-specific durations (§5.2)
    readonly property int hoverIn: ms(90)
    readonly property int hoverOut: ms(140)
    readonly property int pressDown: ms(70)
    readonly property int pressUp: ms(120)
    readonly property int sidebarCollapse: ms(220)
    readonly property int sidebarExpand: ms(260)
    readonly property int peekIn: ms(200)
    readonly property int peekOut: ms(160)
    readonly property int loadingSimulate: ms(3000)
    readonly property int loadingFinish: ms(120)
    readonly property int loadingFade: ms(240)

    // Interaction dwell / dismiss timers (not motion-scaled, §1.5, RAV-29)
    readonly property int peekOpenDelay: 55
    readonly property int peekCloseDelay: 250
    readonly property int dwellDelay: 220

    // Easing curves (§5.1)
    readonly property var easeOutCurve: [0.22, 1.0, 0.36, 1.0, 1.0, 1.0]
    readonly property var easeInOutCurve: [0.4, 0.0, 0.2, 1.0, 1.0, 1.0]
    readonly property var easeInCurve: [0.55, 0.0, 1.0, 0.45, 1.0, 1.0]
    readonly property var popCurve: [0.34, 1.56, 0.64, 1.0, 1.0, 1.0]
}
